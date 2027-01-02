/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "filesystem/Directory.h"
#include "language/LanguageLoader.h"
#include "media/MediaType.h"
#include "music/Artist.h"
#include "music/Song.h"
#include "music/tags/MusicInfoTag.h"
#include "platform/Filesystem.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingsManager.h"
#include "utils/ArtTypes.h"
#include "utils/ItemProperties.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"

#include <fstream>
#include <tuple>
#include <utility>

#include <gtest/gtest.h>

using ::testing::Test;
using ::testing::ValuesIn;
using ::testing::WithParamInterface;

struct TestFileData
{
  const char* file;
  bool use_folder;
  const char* base;
  const char* base2{};
};

struct TestNameData
{
  const char* file;
  bool use_folder;
  const char* name;
  const char* name2{};
};

class AdvancedSettingsResetBase : public Test
{
public:
  AdvancedSettingsResetBase();
};

AdvancedSettingsResetBase::AdvancedSettingsResetBase()
{
  // Force all advanced settings to be reset to defaults
  const auto settings = CServiceBroker::GetSettingsComponent();
  CSettingsManager* settingsMgr = settings->GetSettings()->GetSettingsManager();
  settings->GetAdvancedSettings()->Uninitialize(*settingsMgr);
  settings->GetAdvancedSettings()->Initialize(*settingsMgr);
}

class TestFileItemBasePath : public AdvancedSettingsResetBase,
                             public WithParamInterface<TestFileData>
{
};

class TestFileItemMovieName : public AdvancedSettingsResetBase,
                              public WithParamInterface<TestNameData>
{
};

class TestFileItemLocalMetadataPath : public AdvancedSettingsResetBase,
                                      public WithParamInterface<TestFileData>
{
};

const TestFileData BaseMovies[] = {
    // Linux path tests
    {"/home/user/movies/movie/video_ts/VIDEO_TS.IFO", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/video_ts/VIDEO_TS.IFO", true, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", true, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/BDMV/index.bdmv", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/BDMV/index.bdmv", true, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/BDMV/index.bdmv", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/BDMV/index.bdmv", true, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/movie.iso", false, "/home/user/movies/movie/movie.iso"},
    {"/home/user/movies/movie/file.iso", true, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/movie.iso", false, "/home/user/movies/movie/disc 1/movie.iso"},
    {"/home/user/movies/movie/disc 1/file.iso", true, "/home/user/movies/movie/"},
    {"stack:///path/to/movie_name/cd1/some_file1.avi , /path/to/movie_name/cd2/some_file2.avi",
     false,
     "stack:///path/to/movie_name/cd1/some_file1.avi , /path/to/movie_name/cd2/some_file2.avi"},
    {"stack:///path/to/movie_name/cd1/some_file1.avi , /path/to/movie_name/cd2/some_file2.avi",
     true, "/path/to/movie_name/"},
    // DOS path tests
    {"D:\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", true, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", true, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\BDMV\\index.bdmv", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\BDMV\\index.bdmv", true, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", true, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\movie.iso", false, "D:\\Movies\\Movie\\movie.iso"},
    {"D:\\Movies\\Movie\\file.iso", true, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\movie.iso", false, "D:\\Movies\\Movie\\disc 1\\movie.iso"},
    {"D:\\Movies\\Movie\\disc 1\\file.iso", true, "D:\\Movies\\Movie\\"},
    {"stack://D:\\Movies\\Movie\\Movie - part 1\\some_file1.avi , D:\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     false,
     "stack://D:\\Movies\\Movie\\Movie - part 1\\some_file1.avi , D:\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi"},
    {"stack://D:\\Movies\\Movie\\Movie - part 1\\some_file1.avi , D:\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     true, "D:\\Movies\\Movie\\"},
    // Windows server path tests
    {"\\\\Server\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", false, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", true, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", false,
     "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", true,
     "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\BDMV\\index.bdmv", false, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\BDMV\\index.bdmv", true, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", false, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", true, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\movie.iso", false, "\\\\Server\\Movies\\Movie\\movie.iso"},
    {"\\\\Server\\Movies\\Movie\\file.iso", true, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\movie.iso", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\movie.iso"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\file.iso", true, "\\\\Server\\Movies\\Movie\\"},
    {"stack://\\\\Server\\Movies\\Movie\\Movie - part 1\\some_file1.avi , "
     "\\\\Server\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     false,
     "stack://\\\\Server\\Movies\\Movie\\Movie - part 1\\some_file1.avi , "
     "\\\\Server\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi"},
    {"stack://\\\\Server\\Movies\\Movie\\Movie - part 1\\some_file1.avi , "
     "\\\\Server\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     true, "\\\\Server\\Movies\\Movie\\"},
    // URL path tests with smb://
    {"smb://home/user/movies/movie/video_ts/VIDEO_TS.IFO", false, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/video_ts/VIDEO_TS.IFO", true, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", false,
     "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", true,
     "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/BDMV/index.bdmv", false, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/BDMV/index.bdmv", true, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/BDMV/index.bdmv", false, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/BDMV/index.bdmv", true, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/movie.iso", false, "smb://home/user/movies/movie/movie.iso"},
    {"smb://home/user/movies/movie/file.iso", true, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/movie.iso", false,
     "smb://home/user/movies/movie/disc 1/movie.iso"},
    {"smb://home/user/movies/movie/disc 1/file.iso", true, "smb://home/user/movies/movie/"},
    {"stack://smb://path/to/movie_name/cd1/some_file1.avi , "
     "smb://path/to/movie_name/cd2/some_file2.avi",
     false,
     "stack://smb://path/to/movie_name/cd1/some_file1.avi , "
     "smb://path/to/movie_name/cd2/some_file2.avi"},
    {"stack://smb://path/to/movie_name/cd1/some_file1.avi , "
     "smb://path/to/movie_name/cd2/some_file2.avi",
     true, "smb://path/to/movie_name/"},
    // Embedded smb:// path tests
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     false, "smb://somepath/movie.iso"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     true, "smb://somepath/"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fDisc%25201%252fmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "smb://somepath/Disc 1/movie.iso"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fDisc%25201%252fmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "smb://somepath/"},
    {"bluray://smb%3a%2f%2fsomepath%2f/BDMV/PLAYLIST/00800.mpls", false, "smb://somepath/"},
    {"bluray://smb%3a%2f%2fsomepath%2f/BDMV/PLAYLIST/00800.mpls", true, "smb://somepath/"},
    {"bluray://smb%3a%2f%2fsomepath%2fDisc%201%2f/BDMV/PLAYLIST/00800.mpls", false,
     "smb://somepath/Disc 1/"},
    {"bluray://smb%3a%2f%2fsomepath%2fDisc%201%2f/BDMV/PLAYLIST/00800.mpls", true,
     "smb://somepath/"},
    //
    {"zip://smb%3a%2f%2fsomepath%2fmovies.zip/movie.avi", false,
     "zip://smb%3a%2f%2fsomepath%2fmovies.zip/movie.avi"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies.zip/movie.avi", true, "smb://somepath/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", false,
     "smb://somepath/movies/movie.zip"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", true,
     "smb://somepath/movies/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fmovie.zip/film.avi", false,
     "zip://smb%3a%2f%2fsomepath%2fmovie%2fmovie.zip/film.avi"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2ffilm.zip/film.avi", true, "smb://somepath/movie/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/movie/film.avi", false,
     "zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/movie/film.avi"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2ffilm.zip/movie/film.avi", true,
     "zip://smb%3a%2f%2fsomepath%2fmovies%2ffilm.zip/movie/", "smb://somepath/movies/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", false,
     "zip://smb%3a%2f%2fsomepath%2fmovies%2fmovies.zip/movie/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", true,
     "zip://smb%3a%2f%2fsomepath%2fmovies%2fmovies.zip/movie/", "smb://somepath/movies/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2fmovie_disc.zip/BDMV/index.bdmv", false,
     "smb://somepath/movie/disc 1/movie_disc.zip"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2fmovie_disc.zip/BDMV/index.bdmv", true,
     "smb://somepath/movie/"},
    //
    {"rar://smb%3a%2f%2fsomepath%2fmovies.rar/movie.avi", false,
     "rar://smb%3a%2f%2fsomepath%2fmovies.rar/movie.avi"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies.rar/movie.avi", true, "smb://somepath/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", false,
     "smb://somepath/movies/movie.rar"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", true,
     "smb://somepath/movies/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fmovie.rar/film.avi", false,
     "rar://smb%3a%2f%2fsomepath%2fmovie%2fmovie.rar/film.avi"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2ffilm.rar/film.avi", true, "smb://somepath/movie/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/movie/film.avi", false,
     "rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/movie/film.avi"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2ffilm.rar/movie/film.avi", true,
     "rar://smb%3a%2f%2fsomepath%2fmovies%2ffilm.rar/movie/", "smb://somepath/movies/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", false,
     "rar://smb%3a%2f%2fsomepath%2fmovies%2fmovies.rar/movie/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", true,
     "rar://smb%3a%2f%2fsomepath%2fmovies%2fmovies.rar/movie/", "smb://somepath/movies/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2fmovie_disc.rar/BDMV/index.bdmv", false,
     "smb://somepath/movie/disc 1/movie_disc.rar"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2fmovie_disc.rar/BDMV/index.bdmv", true,
     "smb://somepath/movie/"},
    //
    {"archive://smb%3a%2f%2fsomepath%2fmovies.tar.gz/movie.avi", false,
     "archive://smb%3a%2f%2fsomepath%2fmovies.tar.gz/movie.avi"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies.tar.gz/movie.avi", true, "smb://somepath/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", false,
     "smb://somepath/movies/movie.tar.gz"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", true,
     "smb://somepath/movies/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fmovie.tar.gz/film.avi", false,
     "archive://smb%3a%2f%2fsomepath%2fmovie%2fmovie.tar.gz/film.avi"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2ffilm.tar.gz/film.avi", true,
     "smb://somepath/movie/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/movie/film.avi", false,
     "archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/movie/film.avi"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2ffilm.tar.gz/movie/film.avi", true,
     "archive://smb%3a%2f%2fsomepath%2fmovies%2ffilm.tar.gz/movie/", "smb://somepath/movies/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", false,
     "archive://smb%3a%2f%2fsomepath%2fmovies%2fmovies.tar.gz/movie/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", true,
     "archive://smb%3a%2f%2fsomepath%2fmovies%2fmovies.tar.gz/movie/", "smb://somepath/movies/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2fmovie_disc.tar.gz/BDMV/index.bdmv", false,
     "smb://somepath/movie/disc 1/movie_disc.tar.gz"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2fmovie_disc.tar.gz/BDMV/index.bdmv", true,
     "smb://somepath/movie/"},
    // Embedded linux path tests
    {"bluray://udf%3a%2f%2f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", false,
     "/somepath/movie.iso"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", true,
     "/somepath/"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fDisc%25201%252fmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "/somepath/Disc 1/movie.iso"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fDisc%25201%252fmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "/somepath/"},
    {"bluray://%2fsomepath%2f/BDMV/PLAYLIST/00800.mpls", false, "/somepath/"},
    {"bluray://%2fsomepath%2f/BDMV/PLAYLIST/00800.mpls", true, "/somepath/"},
    {"bluray://%2fsomepath%2fDisc%201%2f/BDMV/PLAYLIST/00800.mpls", false, "/somepath/Disc 1/"},
    {"bluray://%2fsomepath%2fDisc%201%2f/BDMV/PLAYLIST/00800.mpls", true, "/somepath/"},
    //
    {"zip://%2fsomepath%2fmovies.zip/movie.avi", false, "zip://%2fsomepath%2fmovies.zip/movie.avi"},
    {"zip://%2fsomepath%2fmovies.zip/movie.avi", true, "/somepath/"},
    {"zip://%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", false, "/somepath/movies/movie.zip"},
    {"zip://%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", true, "/somepath/movies/"},
    {"zip://%2fsomepath%2fmovie%2fmovie.zip/film.avi", false,
     "zip://%2fsomepath%2fmovie%2fmovie.zip/film.avi"},
    {"zip://%2fsomepath%2fmovie%2ffilm.zip/film.avi", true, "/somepath/movie/"},
    {"zip://%2fsomepath%2fmovies%2fmovie.zip/movie/film.avi", false,
     "zip://%2fsomepath%2fmovies%2fmovie.zip/movie/film.avi"},
    {"zip://%2fsomepath%2fmovies%2ffilm.zip/movie/film.avi", true,
     "zip://%2fsomepath%2fmovies%2ffilm.zip/movie/", "/somepath/movies/"},
    {"zip://%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", false,
     "zip://%2fsomepath%2fmovies%2fmovies.zip/movie/"},
    {"zip://%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", true,
     "zip://%2fsomepath%2fmovies%2fmovies.zip/movie/", "/somepath/movies/"},
    {"zip://%2fsomepath%2fdisc%201%2fmovie.zip/BDMV/index.bdmv", false,
     "/somepath/disc 1/movie.zip"},
    {"zip://%2fsomepath%2fdisc%201%2fmovie.zip/BDMV/index.bdmv", true, "/somepath/"},
    //
    {"rar://%2fsomepath%2fmovies.rar/movie.avi", false, "rar://%2fsomepath%2fmovies.rar/movie.avi"},
    {"rar://%2fsomepath%2fmovies.rar/movie.avi", true, "/somepath/"},
    {"rar://%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", false, "/somepath/movies/movie.rar"},
    {"rar://%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", true, "/somepath/movies/"},
    {"rar://%2fsomepath%2fmovie%2fmovie.rar/film.avi", false,
     "rar://%2fsomepath%2fmovie%2fmovie.rar/film.avi"},
    {"rar://%2fsomepath%2fmovie%2ffilm.rar/film.avi", true, "/somepath/movie/"},
    {"rar://%2fsomepath%2fmovies%2fmovie.rar/movie/film.avi", false,
     "rar://%2fsomepath%2fmovies%2fmovie.rar/movie/film.avi"},
    {"rar://%2fsomepath%2fmovies%2ffilm.rar/movie/film.avi", true,
     "rar://%2fsomepath%2fmovies%2ffilm.rar/movie/", "/somepath/movies/"},
    {"rar://%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", false,
     "rar://%2fsomepath%2fmovies%2fmovies.rar/movie/"},
    {"rar://%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", true,
     "rar://%2fsomepath%2fmovies%2fmovies.rar/movie/", "/somepath/movies/"},
    {"rar://%2fsomepath%2fdisc%201%2fmovie_disc.rar/BDMV/index.bdmv", false,
     "/somepath/disc 1/movie_disc.rar"},
    {"rar://%2fsomepath%2fdisc%201%2fmovie_disc.rar/BDMV/index.bdmv", true, "/somepath/"},
    //
    {"archive://%2fsomepath%2fmovies.tar.gz/movie.avi", false,
     "archive://%2fsomepath%2fmovies.tar.gz/movie.avi"},
    {"archive://%2fsomepath%2fmovies.tar.gz/movie.avi", true, "/somepath/"},
    {"archive://%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", false,
     "/somepath/movies/movie.tar.gz"},
    {"archive://%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", true, "/somepath/movies/"},
    {"archive://%2fsomepath%2fmovie%2fmovie.tar.gz/film.avi", false,
     "archive://%2fsomepath%2fmovie%2fmovie.tar.gz/film.avi"},
    {"archive://%2fsomepath%2fmovie%2ffilm.tar.gz/film.avi", true, "/somepath/movie/"},
    {"archive://%2fsomepath%2fmovies%2fmovie.tar.gz/movie/film.avi", false,
     "archive://%2fsomepath%2fmovies%2fmovie.tar.gz/movie/film.avi"},
    {"archive://%2fsomepath%2fmovies%2ffilm.tar.gz/movie/film.avi", true,
     "archive://%2fsomepath%2fmovies%2ffilm.tar.gz/movie/", "/somepath/movies/"},
    {"archive://%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", false,
     "archive://%2fsomepath%2fmovies%2fmovies.tar.gz/movie/"},
    {"archive://%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", true,
     "archive://%2fsomepath%2fmovies%2fmovies.tar.gz/movie/", "/somepath/movies/"},
    {"archive://%2fsomepath%2fdisc%201%2fmovie.tar.gz/BDMV/index.bdmv", false,
     "/somepath/disc 1/movie.tar.gz"},
    {"archive://%2fsomepath%2fdisc%201%2fmovie.tar.gz/BDMV/index.bdmv", true, "/somepath/"},
    // Embedded DOS path tests
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", false,
     "D:\\movies\\movie.iso"},
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", true,
     "D:\\movies\\"},
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cDisc%25201%255cmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "D:\\movies\\Disc 1\\movie.iso"},
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cDisc%25201%255cmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "D:\\movies\\"},
    {"bluray://D%3a%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", false, "D:\\movie\\"},
    {"bluray://D%3a%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", true, "D:\\movie\\"},
    {"bluray://D%3a%5cmovie%5cDisc%201%5c/BDMV/PLAYLIST/00800.mpls", false, "D:\\movie\\Disc 1\\"},
    {"bluray://D%3a%5cmovie%5cDisc%201%5c/BDMV/PLAYLIST/00800.mpls", true, "D:\\movie\\"},
    //
    {"zip://D%3a%5cmovies%5cmovies.zip/movie.avi", false,
     "zip://D%3a%5cmovies%5cmovies.zip/movie.avi"},
    {"zip://D%3a%5cmovies%5cmovies.zip/movie.avi", true, "D:\\movies\\"},
    {"zip://D%3a%5cmovies%5cmovie.zip/BDMV/index.bdmv", false, "D:\\movies\\movie.zip"},
    {"zip://D%3a%5cmovies%5cmovie.zip/BDMV/index.bdmv", true, "D:\\movies\\"},
    {"zip://D%3a%5cmovies%5cmovie%5cmovie.zip/film.avi", false,
     "zip://D%3a%5cmovies%5cmovie%5cmovie.zip/film.avi"},
    {"zip://D%3a%5cmovies%5cmovie%5cfilm.zip/film.avi", true, "D:\\movies\\movie\\"},
    {"zip://D%3a%5cmovies%5cmovie%5cmovie.zip/movie/film.avi", false,
     "zip://D%3a%5cmovies%5cmovie%5cmovie.zip/movie/film.avi"},
    {"zip://D%3a%5cmovies%5cmovie%5cfilm.zip/movie/film.avi", true,
     "zip://D%3a%5cmovies%5cmovie%5cfilm.zip/movie/", "D:\\movies\\movie\\"},
    {"zip://D%3a%5cmovies%5cmovies.zip/movie/BDMV/index.bdmv", false,
     "zip://D%3a%5cmovies%5cmovies.zip/movie/"},
    {"zip://D%3a%5cmovies%5cmovies.zip/movie/BDMV/index.bdmv", true,
     "zip://D%3a%5cmovies%5cmovies.zip/movie/", "D:\\movies\\"},
    {"zip://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.zip/BDMV/index.bdmv", false,
     "D:\\movies\\movie\\disc 1\\movie.zip"},
    {"zip://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.zip/BDMV/index.bdmv", true,
     "D:\\movies\\movie\\"},
    //
    {"rar://D%3a%5cmovies%5cmovies.rar/movie.avi", false,
     "rar://D%3a%5cmovies%5cmovies.rar/movie.avi"},
    {"rar://D%3a%5cmovies%5cmovies.rar/movie.avi", true, "D:\\movies\\"},
    {"rar://D%3a%5cmovies%5cmovie.rar/BDMV/index.bdmv", false, "D:\\movies\\movie.rar"},
    {"rar://D%3a%5cmovies%5cmovie.rar/BDMV/index.bdmv", true, "D:\\movies\\"},
    {"rar://D%3a%5cmovies%5cmovie%5cmovie.rar/film.avi", false,
     "rar://D%3a%5cmovies%5cmovie%5cmovie.rar/film.avi"},
    {"rar://D%3a%5cmovies%5cmovie%5cfilm.rar/film.avi", true, "D:\\movies\\movie\\"},
    {"rar://D%3a%5cmovies%5cmovie%5cmovie.rar/movie/film.avi", false,
     "rar://D%3a%5cmovies%5cmovie%5cmovie.rar/movie/film.avi"},
    {"rar://D%3a%5cmovies%5cmovie%5cfilm.rar/movie/film.avi", true,
     "rar://D%3a%5cmovies%5cmovie%5cfilm.rar/movie/", "D:\\movies\\movie\\"},
    {"rar://D%3a%5cmovies%5cmovies.rar/movie/BDMV/index.bdmv", false,
     "rar://D%3a%5cmovies%5cmovies.rar/movie/"},
    {"rar://D%3a%5cmovies%5cmovies.rar/movie/BDMV/index.bdmv", true,
     "rar://D%3a%5cmovies%5cmovies.rar/movie/", "D:\\movies\\"},
    {"rar://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.rar/BDMV/index.bdmv", false,
     "D:\\movies\\movie\\disc 1\\movie.rar"},
    {"rar://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.rar/BDMV/index.bdmv", true,
     "D:\\movies\\movie\\"},
    //
    {"archive://D%3a%5cmovies%5cmovies.tar.gz/movie.avi", false,
     "archive://D%3a%5cmovies%5cmovies.tar.gz/movie.avi"},
    {"archive://D%3a%5cmovies%5cmovies.tar.gz/movie.avi", true, "D:\\movies\\"},
    {"archive://D%3a%5cmovies%5cmovie.tar.gz/BDMV/index.bdmv", false, "D:\\movies\\movie.tar.gz"},
    {"archive://D%3a%5cmovies%5cmovie.tar.gz/BDMV/index.bdmv", true, "D:\\movies\\"},
    {"archive://D%3a%5cmovies%5cmovie%5cmovie.tar.gz/film.avi", false,
     "archive://D%3a%5cmovies%5cmovie%5cmovie.tar.gz/film.avi"},
    {"archive://D%3a%5cmovies%5cmovie%5cfilm.tar.gz/film.avi", true, "D:\\movies\\movie\\"},
    {"archive://D%3a%5cmovies%5cmovie%5cmovie.tar.gz/movie/film.avi", false,
     "archive://D%3a%5cmovies%5cmovie%5cmovie.tar.gz/movie/film.avi"},
    {"archive://D%3a%5cmovies%5cmovie%5cfilm.tar.gz/movie/film.avi", true,
     "archive://D%3a%5cmovies%5cmovie%5cfilm.tar.gz/movie/", "D:\\movies\\movie\\"},
    {"archive://D%3a%5cmovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", false,
     "archive://D%3a%5cmovies%5cmovies.tar.gz/movie/"},
    {"archive://D%3a%5cmovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", true,
     "archive://D%3a%5cmovies%5cmovies.tar.gz/movie/", "D:\\movies\\"},
    {"archive://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.tar.gz/BDMV/index.bdmv", false,
     "D:\\movies\\movie\\disc 1\\movie.tar.gz"},
    {"archive://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.tar.gz/BDMV/index.bdmv", true,
     "D:\\movies\\movie\\"},
    // Embedded Windows server path tests
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     false, "\\\\Server\\Movies\\movie.iso"},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     true, "\\\\Server\\Movies\\"},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cMovie%255cDisc%25201%255cmovie.iso%2f/"
     "BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "\\\\Server\\Movies\\Movie\\Disc 1\\movie.iso"},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cMovie%255cDisc%25201%255cmovie.iso%2f/"
     "BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "\\\\Server\\Movies\\Movie\\"},
    {"bluray://%5c%5cServer%5cMovies%5cMovie%5c/BDMV/PLAYLIST/00800.mpls", false,
     "\\\\Server\\Movies\\Movie\\"},
    {"bluray://%5c%5cServer%5cMovies%5cMovie%5c/BDMV/PLAYLIST/00800.mpls", true,
     "\\\\Server\\Movies\\Movie\\"},
    {"bluray://%5c%5cServer%5cMovies%5cMovie%5cDisc%201%5c/BDMV/PLAYLIST/00800.mpls", false,
     "\\\\Server\\Movies\\Movie\\Disc 1\\"},
    {"bluray://%5c%5cServer%5cMovies%5cMovie%5cDisc%201%5c/BDMV/PLAYLIST/00800.mpls", true,
     "\\\\Server\\Movies\\Movie\\"},
    //
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie.avi", false,
     "zip://%5c%5cServer%5cMovies%5cmovies.zip/movie.avi"},
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie.avi", true, "\\\\Server\\Movies\\"},
    {"zip://%5c%5cServer%5cMovies%5cmovie.zip/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\movie.zip"},
    {"zip://%5c%5cServer%5cMovies%5cmovie.zip/BDMV/index.bdmv", true, "\\\\Server\\Movies\\"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cmovie.zip/film.avi", false,
     "zip://%5c%5cServer%5cMovies%5cmovie%5cmovie.zip/film.avi"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cfilm.zip/film.avi", true,
     "\\\\Server\\Movies\\movie\\"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cmovie.zip/movie/film.avi", false,
     "zip://%5c%5cServer%5cMovies%5cmovie%5cmovie.zip/movie/film.avi"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cfilm.zip/movie/film.avi", true,
     "zip://%5c%5cServer%5cMovies%5cmovie%5cfilm.zip/movie/", "\\\\Server\\Movies\\movie\\"},
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie/BDMV/index.bdmv", false,
     "zip://%5c%5cServer%5cMovies%5cmovies.zip/movie/"},
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie/BDMV/index.bdmv", true,
     "zip://%5c%5cServer%5cMovies%5cmovies.zip/movie/", "\\\\Server\\Movies\\"},
    {"zip://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.zip/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\movie.zip"},
    {"zip://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.zip/BDMV/index.bdmv", true,
     "\\\\Server\\Movies\\Movie\\"},
    //
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie.avi", false,
     "rar://%5c%5cServer%5cMovies%5cmovies.rar/movie.avi"},
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie.avi", true, "\\\\Server\\Movies\\"},
    {"rar://%5c%5cServer%5cMovies%5cmovie.rar/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\movie.rar"},
    {"rar://%5c%5cServer%5cMovies%5cmovie.rar/BDMV/index.bdmv", true, "\\\\Server\\Movies\\"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cmovie.rar/film.avi", false,
     "rar://%5c%5cServer%5cMovies%5cmovie%5cmovie.rar/film.avi"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cfilm.rar/film.avi", true,
     "\\\\Server\\Movies\\movie\\"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cmovie.rar/movie/film.avi", false,
     "rar://%5c%5cServer%5cMovies%5cmovie%5cmovie.rar/movie/film.avi"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cfilm.rar/movie/film.avi", true,
     "rar://%5c%5cServer%5cMovies%5cmovie%5cfilm.rar/movie/", "\\\\Server\\Movies\\movie\\"},
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie/BDMV/index.bdmv", false,
     "rar://%5c%5cServer%5cMovies%5cmovies.rar/movie/"},
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie/BDMV/index.bdmv", true,
     "rar://%5c%5cServer%5cMovies%5cmovies.rar/movie/", "\\\\Server\\Movies\\"},
    {"rar://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.rar/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\movie.rar"},
    {"rar://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.rar/BDMV/index.bdmv", true,
     "\\\\Server\\Movies\\Movie\\"},
    //
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie.avi", false,
     "archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie.avi"},
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie.avi", true, "\\\\Server\\Movies\\"},
    {"archive://%5c%5cServer%5cMovies%5cmovie.tar.gz/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\movie.tar.gz"},
    {"archive://%5c%5cServer%5cMovies%5cmovie.tar.gz/BDMV/index.bdmv", true,
     "\\\\Server\\Movies\\"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cmovie.tar.gz/film.avi", false,
     "archive://%5c%5cServer%5cMovies%5cmovie%5cmovie.tar.gz/film.avi"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cfilm.tar.gz/film.avi", true,
     "\\\\Server\\Movies\\movie\\"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cmovie.tar.gz/movie/film.avi", false,
     "archive://%5c%5cServer%5cMovies%5cmovie%5cmovie.tar.gz/movie/film.avi"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cfilm.tar.gz/movie/film.avi", true,
     "archive://%5c%5cServer%5cMovies%5cmovie%5cfilm.tar.gz/movie/", "\\\\Server\\Movies\\movie\\"},
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", false,
     "archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie/"},
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", true,
     "archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie/", "\\\\Server\\Movies\\"},
    {"archive://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.tar.gz/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\movie.tar.gz"},
    {"archive://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.tar.gz/BDMV/index.bdmv", true,
     "\\\\Server\\Movies\\Movie\\"}};

TEST_P(TestFileItemBasePath, GetBaseMoviePath)
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  const bool old = settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives;
  settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives = false;

  CFileItem item{GetParam().file, false};
  std::string path = item.GetBaseMoviePath(GetParam().use_folder);
  std::string compare = GetParam().base;
  EXPECT_EQ(compare, path);

  settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives = true;

  path = item.GetBaseMoviePath(GetParam().use_folder);
  compare = GetParam().base2 ? GetParam().base2 : GetParam().base;
  EXPECT_EQ(compare, path);

  settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives = old;
}

INSTANTIATE_TEST_SUITE_P(BaseNameMovies, TestFileItemBasePath, ValuesIn(BaseMovies));

const TestNameData BaseNames[] = {
    // Linux path tests
    {"/home/user/movies/movie/video_ts/VIDEO_TS.IFO", false, "movie"},
    {"/home/user/movies/movie/video_ts/VIDEO_TS.IFO", true, "movie"},
    {"/home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", false, "movie"},
    {"/home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", true, "movie"},
    {"/home/user/movies/movie/BDMV/index.bdmv", false, "movie"},
    {"/home/user/movies/movie/BDMV/index.bdmv", true, "movie"},
    {"/home/user/movies/movie/disc 1/BDMV/index.bdmv", false, "movie"},
    {"/home/user/movies/movie/disc 1/BDMV/index.bdmv", true, "movie"},
    {"/home/user/movies/movie/movie.iso", false, "movie"},
    {"/home/user/movies/movie/file.iso", true, "movie"},
    {"/home/user/movies/movie/disc 1/movie.iso", false, "movie"},
    {"/home/user/movies/movie/disc 1/file.iso", true, "movie"},
    {"stack:///path/to/movie_folder/cd1/movie_file1.avi , "
     "/path/to/movie_folder/cd2/movie_file2.avi",
     false, "movie"},
    {"stack:///path/to/movie/cd1/some_file1.avi , /path/to/movie/cd2/some_file2.avi", true,
     "movie"},
    // DOS path tests
    {"D:\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", false, "Movie"},
    {"D:\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", true, "Movie"},
    {"D:\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", false, "Movie"},
    {"D:\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", true, "Movie"},
    {"D:\\Movies\\Movie\\BDMV\\index.bdmv", false, "Movie"},
    {"D:\\Movies\\Movie\\BDMV\\index.bdmv", true, "Movie"},
    {"D:\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", false, "Movie"},
    {"D:\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", true, "Movie"},
    {"D:\\Movies\\Movie\\movie.iso", false, "movie"},
    {"D:\\Movies\\Movie\\file.iso", true, "Movie"},
    {"D:\\Movies\\Movie\\disc 1\\movie.iso", false, "movie"},
    {"D:\\Movies\\Movie\\disc 1\\file.iso", true, "Movie"},
    {"stack://D:\\Movies\\Movie\\movie_file1.avi , D:\\Movies\\Movie\\Movie - part "
     "2\\movie_file2.avi",
     false, "movie"},
    {"stack://D:\\Movies\\Movie\\Movie - part 1\\some_file1.avi , D:\\Movies\\Movie\\Movie - "
     "part "
     "2\\some_file2.avi",
     true, "Movie"},
    // Windows server path tests
    {"\\\\Server\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", false, "Movie"},
    {"\\\\Server\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", true, "Movie"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", false, "Movie"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", true, "Movie"},
    {"\\\\Server\\Movies\\Movie\\BDMV\\index.bdmv", false, "Movie"},
    {"\\\\Server\\Movies\\Movie\\BDMV\\index.bdmv", true, "Movie"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", false, "Movie"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", true, "Movie"},
    {"\\\\Server\\Movies\\Movie\\movie.iso", false, "movie"},
    {"\\\\Server\\Movies\\Movie\\file.iso", true, "Movie"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\movie.iso", false, "movie"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\file.iso", true, "Movie"},
    {"stack://\\\\Server\\Movies\\Movie\\movie_file1.avi , "
     "\\\\Server\\Movies\\Movie\\movie_file2.avi",
     false, "movie"},
    {"stack://\\\\Server\\Movies\\Movie\\Movie - part 1\\some_file1.avi , "
     "\\\\Server\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     true, "Movie"},
    // URL path tests with smb://
    {"smb://home/user/movies/movie/video_ts/VIDEO_TS.IFO", false, "movie"},
    {"smb://home/user/movies/movie/video_ts/VIDEO_TS.IFO", true, "movie"},
    {"smb://home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", false, "movie"},
    {"smb://home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", true, "movie"},
    {"smb://home/user/movies/movie/BDMV/index.bdmv", false, "movie"},
    {"smb://home/user/movies/movie/BDMV/index.bdmv", true, "movie"},
    {"smb://home/user/movies/movie/disc 1/BDMV/index.bdmv", false, "movie"},
    {"smb://home/user/movies/movie/disc 1/BDMV/index.bdmv", true, "movie"},
    {"smb://home/user/movies/movie/movie.iso", false, "movie"},
    {"smb://home/user/movies/movie/file.iso", true, "movie"},
    {"smb://home/user/movies/movie/disc 1/movie.iso", false, "movie"},
    {"smb://home/user/movies/movie/disc 1/file.iso", true, "movie"},
    {"stack://smb://path/to/movie_name/cd1/movie_file1.avi , "
     "smb://path/to/movie_name/cd2/movie_file2.avi",
     false, "movie"},
    {"stack://smb://path/to/movie/cd1/some_file1.avi , "
     "smb://path/to/movie/cd2/some_file2.avi",
     true, "movie"},
    // Embedded smb:// path tests
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     false, "movie"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%252ffilm.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie%252fDisc%25201%252ffilm.iso%2f/"
     "BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://smb%3a%2f%2fsomepath%2fmovie%2f/BDMV/PLAYLIST/00800.mpls", false, "movie"},
    {"bluray://smb%3a%2f%2fsomepath%2fmovie%2f/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    {"bluray://smb%3a%2f%2fsomepath%2fmovie%2fDisc%201%2f/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    //
    {"zip://smb%3a%2f%2fsomepath%2fmovies.zip/movie.avi", false, "movie"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies.zip/movie.avi", true, ""},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", false, "movie"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", true, "movies"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fmovie.zip/film.avi", false, "film"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2ffilm.zip/film.avi", true, "movie"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovie.zip/movie/film.avi", false, "film"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2ffilm.zip/movie/film.avi", true, "movie", "movies"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", false, "movie"},
    {"zip://smb%3a%2f%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", true, "movie",
     "movies"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.zip/BDMV/index.bdmv", false, "film"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.zip/BDMV/index.bdmv", true, "movie"},
    //
    {"rar://smb%3a%2f%2fsomepath%2fmovies.rar/movie.avi", false, "movie"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies.rar/movie.avi", true, ""},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", false, "movie"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", true, "movies"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fmovie.rar/film.avi", false, "film"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2ffilm.rar/film.avi", true, "movie"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovie.rar/movie/film.avi", false, "film"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2ffilm.rar/movie/film.avi", true, "movie", "movies"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", false, "movie"},
    {"rar://smb%3a%2f%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", true, "movie",
     "movies"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.rar/BDMV/index.bdmv", false, "film"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.rar/BDMV/index.bdmv", true, "movie"},
    //
    {"archive://smb%3a%2f%2fsomepath%2fmovies.tar.gz/movie.avi", false, "movie"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies.tar.gz/movie.avi", true, ""},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", false, "movie"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", true, "movies"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fmovie.tar.gz/film.avi", false, "film"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2ffilm.tar.gz/film.avi", true, "movie"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovie.tar.gz/movie/film.avi", false, "film"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2ffilm.tar.gz/movie/film.avi", true, "movie",
     "movies"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", false,
     "movie"},
    {"archive://smb%3a%2f%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", true, "movie",
     "movies"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.tar.gz/BDMV/index.bdmv", false,
     "film"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.tar.gz/BDMV/index.bdmv", true,
     "movie"},
    // Embedded linux path tests
    {"bluray://udf%3a%2f%2f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", false,
     "movie"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fmovie%252ffile.iso%2f/BDMV/PLAYLIST/00800.mpls", true,
     "movie"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fmovie%252fDisc%25201%252ffilm.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://%2fsomepath%2fmovie%2f/BDMV/PLAYLIST/00800.mpls", false, "movie"},
    {"bluray://%2fsomepath%2fmovie%2f/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    {"bluray://%2fsomepath%2fmovie%2fDisc%201%2f/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    //
    {"zip://%2fsomepath%2fmovies.zip/movie.avi", false, "movie"},
    {"zip://%2fsomepath%2fmovies.zip/movie.avi", true, "somepath"},
    {"zip://%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", false, "movie"},
    {"zip://%2fsomepath%2fmovies%2fmovie.zip/BDMV/index.bdmv", true, "movies"},
    {"zip://%2fsomepath%2fmovie%2fmovie.zip/film.avi", false, "film"},
    {"zip://%2fsomepath%2fmovie%2ffilm.zip/film.avi", true, "movie"},
    {"zip://%2fsomepath%2fmovies%2fmovie.zip/movie/film.avi", false, "film"},
    {"zip://%2fsomepath%2fmovies%2ffilm.zip/movie/film.avi", true, "movie", "movies"},
    {"zip://%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", false, "movie"},
    {"zip://%2fsomepath%2fmovies%2fmovies.zip/movie/BDMV/index.bdmv", true, "movie", "movies"},
    {"zip://%2fsomepath%2fmovie%2fmovie%2fdisc%201%2ffilm.zip/BDMV/index.bdmv", false, "film"},
    {"zip://%2fsomepath%2fmovie%2fmovie%2fdisc%201%2ffilm.zip/BDMV/index.bdmv", true, "movie"},
    //
    {"rar://%2fsomepath%2fmovies.rar/movie.avi", false, "movie"},
    {"rar://%2fsomepath%2fmovies.rar/movie.avi", true, "somepath"},
    {"rar://%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", false, "movie"},
    {"rar://%2fsomepath%2fmovies%2fmovie.rar/BDMV/index.bdmv", true, "movies"},
    {"rar://%2fsomepath%2fmovie%2fmovie.rar/film.avi", false, "film"},
    {"rar://%2fsomepath%2fmovie%2ffilm.rar/film.avi", true, "movie"},
    {"rar://%2fsomepath%2fmovies%2fmovie.rar/movie/film.avi", false, "film"},
    {"rar://%2fsomepath%2fmovies%2ffilm.rar/movie/film.avi", true, "movie", "movies"},
    {"rar://%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", false, "movie"},
    {"rar://%2fsomepath%2fmovies%2fmovies.rar/movie/BDMV/index.bdmv", true, "movie", "movies"},
    {"rar://%2fsomepath%2fmovie%2fdisc%201%2ffilm.rar/BDMV/index.bdmv", false, "film"},
    {"rar://%2fsomepath%2fmovie%2fdisc%201%2ffilm.rar/BDMV/index.bdmv", true, "movie"},
    //
    {"archive://%2fsomepath%2fmovies.tar.gz/movie.avi", false, "movie"},
    {"archive://%2fsomepath%2fmovies.tar.gz/movie.avi", true, "somepath"},
    {"archive://%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", false, "movie"},
    {"archive://%2fsomepath%2fmovies%2fmovie.tar.gz/BDMV/index.bdmv", true, "movies"},
    {"archive://%2fsomepath%2fmovie%2fmovie.tar.gz/film.avi", false, "film"},
    {"archive://%2fsomepath%2fmovie%2ffilm.tar.gz/film.avi", true, "movie"},
    {"archive://%2fsomepath%2fmovies%2fmovie.tar.gz/movie/film.avi", false, "film"},
    {"archive://%2fsomepath%2fmovies%2ffilm.tar.gz/movie/film.avi", true, "movie", "movies"},
    {"archive://%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", false, "movie"},
    {"archive://%2fsomepath%2fmovies%2fmovies.tar.gz/movie/BDMV/index.bdmv", true, "movie",
     "movies"},
    {"archive://%2fsomepath%2fmovie%2fdisc%201%2ffilm.tar.gz/BDMV/index.bdmv", false, "film"},
    {"archive://%2fsomepath%2fmovie%2fdisc%201%2ffilm.tar.gz/BDMV/index.bdmv", true, "movie"},
    // Embedded DOS path tests
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", false,
     "movie"},
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cmovie%255cfilm.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cmovie%255cDisc%25201%255cfilm.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://D%3a%5csomepath%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", false, "movie"},
    {"bluray://D%3a%5csomepath%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    {"bluray://D%3a%5csomepath%5cmovie%5cDisc%201%5c/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    //
    {"zip://C%3a%5cmovies%5cmovies.zip/movie.avi", false, "movie"},
    {"zip://C%3a%5cmovies%5cmovies.zip/movie.avi", true, "movies"},
    {"zip://C%3a%5cmovies%5cmovie.zip/BDMV/index.bdmv", false, "movie"},
    {"zip://C%3a%5cmovies%5cmovie.zip/BDMV/index.bdmv", true, "movies"},
    {"zip://C%3a%5cmovies%5cmovie%5cmovie.zip/film.avi", false, "film"},
    {"zip://C%3a%5cmovies%5cmovie%5cfilm.zip/film.avi", true, "movie"},
    {"zip://C%3a%5cmovies%5cmovie%5cmovie.zip/movie/film.avi", false, "film"},
    {"zip://C%3a%5cmovies%5cmovie%5cfilm.zip/movie/film.avi", true, "movie", "movie"},
    {"zip://C%3a%5cmovies%5cmovies.zip/movie/BDMV/index.bdmv", false, "movie"},
    {"zip://C%3a%5cmovies%5cmovies.zip/movie/BDMV/index.bdmv", true, "movie", "movies"},
    {"zip://C%3a%5cmovies%5cmovie%5cdisc%201%5cfilm.zip/BDMV/index.bdmv", false, "film"},
    {"zip://C%3a%5cmovies%5cmovie%5cdisc%201%5cfilm.zip/BDMV/index.bdmv", true, "movie"},
    //
    {"rar://C%3a%5cmovies%5cmovies.rar/movie.avi", false, "movie"},
    {"rar://C%3a%5cmovies%5cmovies.rar/movie.avi", true, "movies"},
    {"rar://C%3a%5cmovies%5cmovie.rar/BDMV/index.bdmv", false, "movie"},
    {"rar://C%3a%5cmovies%5cmovie.rar/BDMV/index.bdmv", true, "movies"},
    {"rar://C%3a%5cmovies%5cmovie%5cmovie.rar/film.avi", false, "film"},
    {"rar://C%3a%5cmovies%5cmovie%5cfilm.rar/film.avi", true, "movie"},
    {"rar://C%3a%5cmovies%5cmovie%5cmovie.rar/movie/film.avi", false, "film"},
    {"rar://C%3a%5cmovies%5cmovie%5cfilm.rar/movie/film.avi", true, "movie", "movie"},
    {"rar://C%3a%5cmovies%5cmovies.rar/movie/BDMV/index.bdmv", false, "movie"},
    {"rar://C%3a%5cmovies%5cmovies.rar/movie/BDMV/index.bdmv", true, "movie", "movies"},
    {"rar://C%3a%5cmovies%5cmovie%5cdisc%201%5cfilm.rar/BDMV/index.bdmv", false, "film"},
    {"rar://C%3a%5cmovies%5cmovie%5cdisc%201%5cfilm.rar/BDMV/index.bdmv", true, "movie"},
    //
    {"archive://C%3a%5cmovies%5cmovies.tar.gz/movie.avi", false, "movie"},
    {"archive://C%3a%5cmovies%5cmovies.tar.gz/movie.avi", true, "movies"},
    {"archive://C%3a%5cmovies%5cmovie.tar.gz/BDMV/index.bdmv", false, "movie"},
    {"archive://C%3a%5cmovies%5cmovie.tar.gz/BDMV/index.bdmv", true, "movies"},
    {"archive://C%3a%5cmovies%5cmovie%5cmovie.tar.gz/film.avi", false, "film"},
    {"archive://C%3a%5cmovies%5cmovie%5cfilm.tar.gz/film.avi", true, "movie"},
    {"archive://C%3a%5cmovies%5cmovie%5cmovie.tar.gz/movie/film.avi", false, "film"},
    {"archive://C%3a%5cmovies%5cmovie%5cfilm.tar.gz/movie/film.avi", true, "movie", "movie"},
    {"archive://C%3a%5cmovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", false, "movie"},
    {"archive://C%3a%5cmovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", true, "movie", "movies"},
    {"archive://C%3a%5cmovies%5cmovie%5cdisc%201%5cfilm.tar.gz/BDMV/index.bdmv", false, "film"},
    {"archive://C%3a%5cmovies%5cmovie%5cdisc%201%5cfilm.tar.gz/BDMV/index.bdmv", true, "movie"},
    // Embedded Windows server path tests
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     false, "movie"},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie%255cfilm.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://"
     "udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie%255cDisc%25201%255cmovie.iso%2f/"
     "BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     true, "movie"},
    {"bluray://%5c%5csomepath%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", false, "movie"},
    {"bluray://%5c%5csomepath%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    {"bluray://%5c%5csomepath%5cmovie%5cDisc%201%5c/BDMV/PLAYLIST/00800.mpls", true, "movie"},
    //
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie.avi", false, "movie"},
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie.avi", true, "Movies"},
    {"zip://%5c%5cServer%5cMovies%5cmovie.zip/BDMV/index.bdmv", false, "movie"},
    {"zip://%5c%5cServer%5cMovies%5cmovie.zip/BDMV/index.bdmv", true, "Movies"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cmovie.zip/film.avi", false, "film"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cfilm.zip/film.avi", true, "movie"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cmovie.zip/movie/film.avi", false, "film"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cfilm.zip/movie/film.avi", true, "movie", "movie"},
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie/BDMV/index.bdmv", false, "movie"},
    {"zip://%5c%5cServer%5cMovies%5cmovies.zip/movie/BDMV/index.bdmv", true, "movie", "Movies"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cdisc%201%5cfilm.zip/BDMV/index.bdmv", false, "film"},
    {"zip://%5c%5cServer%5cMovies%5cmovie%5cdisc%201%5cfilm.zip/BDMV/index.bdmv", true, "movie"},
    //
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie.avi", false, "movie"},
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie.avi", true, "Movies"},
    {"rar://%5c%5cServer%5cMovies%5cmovie.rar/BDMV/index.bdmv", false, "movie"},
    {"rar://%5c%5cServer%5cMovies%5cmovie.rar/BDMV/index.bdmv", true, "Movies"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cmovie.rar/film.avi", false, "film"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cfilm.rar/film.avi", true, "movie"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cmovie.rar/movie/film.avi", false, "film"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cfilm.rar/movie/film.avi", true, "movie", "movie"},
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie/BDMV/index.bdmv", false, "movie"},
    {"rar://%5c%5cServer%5cMovies%5cmovies.rar/movie/BDMV/index.bdmv", true, "movie", "Movies"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cdisc%201%5cfilm.rar/BDMV/index.bdmv", false, "film"},
    {"rar://%5c%5cServer%5cMovies%5cmovie%5cdisc%201%5cfilm.rar/BDMV/index.bdmv", true, "movie"},
    //
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie.avi", false, "movie"},
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie.avi", true, "Movies"},
    {"archive://%5c%5cServer%5cMovies%5cmovie.tar.gz/BDMV/index.bdmv", false, "movie"},
    {"archive://%5c%5cServer%5cMovies%5cmovie.tar.gz/BDMV/index.bdmv", true, "Movies"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cmovie.tar.gz/film.avi", false, "film"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cfilm.tar.gz/film.avi", true, "movie"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cmovie.tar.gz/movie/film.avi", false, "film"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cfilm.tar.gz/movie/film.avi", true, "movie",
     "movie"},
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", false, "movie"},
    {"archive://%5c%5cServer%5cMovies%5cmovies.tar.gz/movie/BDMV/index.bdmv", true, "movie",
     "Movies"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cdisc%201%5cfilm.tar.gz/BDMV/index.bdmv", false,
     "film"},
    {"archive://%5c%5cServer%5cMovies%5cmovie%5cdisc%201%5cfilm.tar.gz/BDMV/index.bdmv", true,
     "movie"}};

TEST_P(TestFileItemMovieName, GetMovieName)
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  const bool old = settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives;
  settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives = false;

  CFileItem item{GetParam().file, false};
  std::string path = item.GetMovieName(GetParam().use_folder);
  std::string compare = GetParam().name;
  EXPECT_EQ(compare, path);

  settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives = true;

  path = item.GetMovieName(GetParam().use_folder);
  compare = GetParam().name2 ? GetParam().name2 : GetParam().name;
  EXPECT_EQ(compare, path);

  settings->GetAdvancedSettings()->m_ignoreFolderNamesInArchives = old;
}

INSTANTIATE_TEST_SUITE_P(NameMovies, TestFileItemMovieName, ValuesIn(BaseNames));

TEST(TestFileItemMovieNamePlus, ScannerSeesAPlusAsASpace)
{
  const CFileItem item{"smb://server/Movies/The+Matrix+1999.mkv", false};
  EXPECT_EQ("The Matrix 1999", item.GetMovieName());
}

const TestFileData BasePaths[] = {
    // Linux path tests
    {"/home/user/movies/movie/", true, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/video_ts/VIDEO_TS.IFO", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", false,
     "/home/user/movies/movie/disc 1/"},
    {"/home/user/movies/movie/BDMV/index.bdmv", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/BDMV/index.bdmv", false, "/home/user/movies/movie/disc 1/"},
    {"/home/user/movies/movie/movie.iso", false, "/home/user/movies/movie/"},
    {"/home/user/movies/movie/disc 1/movie.iso", false, "/home/user/movies/movie/disc 1/"},
    {"stack:///path/to/movie_name/cd1/some_file1.avi , /path/to/movie_name/cd2/some_file2.avi",
     false, "/path/to/movie_name/"},
    // DOS path tests
    {"D:\\Movies\\Movie\\", true, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", false, "D:\\Movies\\Movie\\disc 1\\"},
    {"D:\\Movies\\Movie\\BDMV\\index.bdmv", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", false, "D:\\Movies\\Movie\\disc 1\\"},
    {"D:\\Movies\\Movie\\movie.iso", false, "D:\\Movies\\Movie\\"},
    {"D:\\Movies\\Movie\\disc 1\\movie.iso", false, "D:\\Movies\\Movie\\disc 1\\"},
    {"stack://D:\\Movies\\Movie\\Movie - part 1\\some_file1.avi , D:\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     false, "D:\\Movies\\Movie\\"},
    // Windows server path tests
    {"\\\\Server\\Movies\\Movie\\", true, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\video_ts\\VIDEO_TS.IFO", false, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\video_ts\\VIDEO_TS.IFO", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"\\\\Server\\Movies\\Movie\\BDMV\\index.bdmv", false, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\BDMV\\index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"\\\\Server\\Movies\\Movie\\movie.iso", false, "\\\\Server\\Movies\\Movie\\"},
    {"\\\\Server\\Movies\\Movie\\disc 1\\movie.iso", false, "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"stack://\\\\Server\\Movies\\Movie\\Movie - part 1\\some_file1.avi , "
     "\\\\Server\\Movies\\Movie\\Movie - part "
     "2\\some_file2.avi",
     false, "\\\\Server\\Movies\\Movie\\"},
    // URL path tests with smb://
    {"smb://home/user/movies/movie/", true, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/video_ts/VIDEO_TS.IFO", false, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/video_ts/VIDEO_TS.IFO", false,
     "smb://home/user/movies/movie/disc 1/"},
    {"smb://home/user/movies/movie/BDMV/index.bdmv", false, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/BDMV/index.bdmv", false,
     "smb://home/user/movies/movie/disc 1/"},
    {"smb://home/user/movies/movie/movie.iso", false, "smb://home/user/movies/movie/"},
    {"smb://home/user/movies/movie/disc 1/movie.iso", false,
     "smb://home/user/movies/movie/disc 1/"},
    {"stack://smb://path/to/movie_name/cd1/some_file1.avi , "
     "smb://path/to/movie_name/cd2/some_file2.avi",
     false, "smb://path/to/movie_name/"},
    // Embedded smb:// path tests
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     false, "smb://somepath/"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fdisc%25201%252fmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "smb://somepath/disc 1/"},
    {"bluray://smb%3a%2f%2fsomepath%2f/BDMV/PLAYLIST/00800.mpls", false, "smb://somepath/"},
    {"bluray://smb%3a%2f%2fsomepath%2fdisc%201%2f/BDMV/PLAYLIST/00800.mpls", false,
     "smb://somepath/disc 1/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie.zip/BDMV/index.bdmv", false, "smb://somepath/"},
    {"zip://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.zip/BDMV/index.bdmv", false,
     "smb://somepath/movie/disc 1/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie.rar/BDMV/index.bdmv", false, "smb://somepath/"},
    {"rar://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.rar/BDMV/index.bdmv", false,
     "smb://somepath/movie/disc 1/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie.tar.gz/BDMV/index.bdmv", false, "smb://somepath/"},
    {"archive://smb%3a%2f%2fsomepath%2fmovie%2fdisc%201%2ffilm.tar.gz/BDMV/index.bdmv", false,
     "smb://somepath/movie/disc 1/"},
    // Embedded linux path tests
    {"bluray://udf%3a%2f%2f%252fsomepath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", false,
     "/somepath/"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fdisc%25201%252fmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "/somepath/disc 1/"},
    {"bluray://%2fsomepath%2f/BDMV/PLAYLIST/00800.mpls", false, "/somepath/"},
    {"bluray://%2fsomepath%2fdisc%201%2f/BDMV/PLAYLIST/00800.mpls", false, "/somepath/disc 1/"},
    {"zip://%2fsomepath%2fmovie.zip/BDMV/index.bdmv", false, "/somepath/"},
    {"zip://%2fsomepath%2fdisc%201%2fmovie.zip/BDMV/index.bdmv", false, "/somepath/disc 1/"},
    {"rar://%2fsomepath%2fmovie.rar/BDMV/index.bdmv", false, "/somepath/"},
    {"rar://%2fsomepath%2fdisc%201%2fmovie_disc.rar/BDMV/index.bdmv", false, "/somepath/disc 1/"},
    {"archive://%2fsomepath%2fmovie.tar.gz/BDMV/index.bdmv", false, "/somepath/"},
    {"archive://%2fsomepath%2fdisc%201%2fmovie.tar.gz/BDMV/index.bdmv", true, "/somepath/disc 1/"},
    // Embedded DOS path tests
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls", false,
     "D:\\movies\\"},
    {"bluray://udf%3a%2f%2fD%253a%255cmovies%255cdisc%25201%255cmovie.iso%2f/BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "D:\\movies\\disc 1\\"},
    {"bluray://D%3a%5cmovie%5c/BDMV/PLAYLIST/00800.mpls", false, "D:\\movie\\"},
    {"bluray://D%3a%5cmovie%5cdisc%201%5c/BDMV/PLAYLIST/00800.mpls", false, "D:\\movie\\disc 1\\"},
    {"zip://D%3a%5cmovies%5cmovie.zip/BDMV/index.bdmv", false, "D:\\movies\\"},
    {"zip://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.zip/BDMV/index.bdmv", false,
     "D:\\movies\\movie\\disc 1\\"},
    {"rar://D%3a%5cmovies%5cmovie.rar/BDMV/index.bdmv", false, "D:\\movies\\"},
    {"rar://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.rar/BDMV/index.bdmv", false,
     "D:\\movies\\movie\\disc 1\\"},
    {"archive://D%3a%5cmovies%5cmovie.tar.gz/BDMV/index.bdmv", false, "D:\\movies\\"},
    {"archive://D%3a%5cmovies%5cmovie%5cdisc%201%5cmovie.tar.gz/BDMV/index.bdmv", false,
     "D:\\movies\\movie\\disc 1\\"},
    // Embedded Windows server path tests
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     false, "\\\\Server\\Movies\\"},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cMovie%255cdisc%25201%255cmovie.iso%2f/"
     "BDMV/"
     "PLAYLIST/"
     "00800.mpls",
     false, "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"bluray://%5c%5cServer%5cMovies%5cMovie%5c/BDMV/PLAYLIST/00800.mpls", false,
     "\\\\Server\\Movies\\Movie\\"},
    {"bluray://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5c/BDMV/PLAYLIST/00800.mpls", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"zip://%5c%5cServer%5cMovies%5cmovie.zip/BDMV/index.bdmv", false, "\\\\Server\\Movies\\"},
    {"zip://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.zip/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"rar://%5c%5cServer%5cMovies%5cmovie.rar/BDMV/index.bdmv", false, "\\\\Server\\Movies\\"},
    {"rar://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.rar/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\"},
    {"archive://%5c%5cServer%5cMovies%5cmovie.tar.gz/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\"},
    {"archive://%5c%5cServer%5cMovies%5cMovie%5cdisc%201%5cmovie.tar.gz/BDMV/index.bdmv", false,
     "\\\\Server\\Movies\\Movie\\disc 1\\"}};

TEST_P(TestFileItemLocalMetadataPath, GetLocalMetadataPath)
{
  CFileItem item{GetParam().file, false};
  item.SetFolder(GetParam().use_folder);
  EXPECT_EQ(GetParam().base, item.GetLocalMetadataPath());
}

INSTANTIATE_TEST_SUITE_P(NameMovies, TestFileItemLocalMetadataPath, ValuesIn(BasePaths));

TEST(TestFileItem, TestSimplePathSet)
{
  CFileItem item{"/local/path/regular/file.txt", false};
  item.SetDynPath("/local/path/dynamic/file.txt");

  EXPECT_EQ("/local/path/regular/file.txt", item.GetURL().Get());
  EXPECT_EQ("/local/path/dynamic/file.txt", item.GetDynURL().Get());
}

TEST(TestFileItem, WhatIsInAnArchiveIsReadOnly)
{
  EXPECT_FALSE(CFileItem("/movies/Film.zip", false).IsReadOnly());
  EXPECT_TRUE(CFileItem("zip://%2fmovies%2fFilm.zip/Film.avi", false).IsReadOnly());
  EXPECT_TRUE(CFileItem("zip://%2fmovies%2fFilm.zip/", true).IsReadOnly());
}

TEST(TestFileItem, PathAndLabelAsTheyAre)
{
  const CFileItem item{"/local/path/folder", "label"};
  EXPECT_EQ(item.GetPath(), "/local/path/folder");
  EXPECT_EQ(item.GetLabel(), "label");
  EXPECT_FALSE(item.IsFolder());
  EXPECT_TRUE(item.GetMimeType().empty());

  const std::string label{"other"};
  EXPECT_EQ(CFileItem("/local/path/file.txt", label).GetLabel(), "other");
}

namespace
{
// A plugin item as it looks once playback has resolved it: the path is still the original
// plugin url, and the dyn path is the thing actually being played.
// See CPluginDirectory::GetPluginResult.
CFileItem MakeResolvedPluginItem()
{
  CFileItem item{"plugin://plugin.video.test/play/1", false};
  item.SetDynPath("/resolved/real-stream.mkv");
  return item;
}

// What an add-on hands to Player.updateInfoTag: the original url, and no dyn path of its own.
CFileItem MakeAddonUpdateItem()
{
  CFileItem item{"plugin://plugin.video.test/play/1", false};
  return item;
}
} // namespace

TEST(TestFileItem, UpdateInfoKeepsAResolvedDynPath)
{
  CFileItem target = MakeResolvedPluginItem();

  CFileItem source = MakeAddonUpdateItem();
  source.SetLabel("Updated title");

  target.UpdateInfo(source);

  EXPECT_EQ("Updated title", target.GetLabel());
  EXPECT_EQ("/resolved/real-stream.mkv", target.GetDynPath());
}

TEST(TestFileItem, UpdateInfoUpdatesLabelForResolvedStrm)
{
  CFileItem target{"/library/movie.strm", false};
  target.SetDynPath("https://example.com/movie.mp4");
  target.SetLabel("Library title");

  CFileItem source{"/library/movie.strm", false};
  source.SetDynPath("https://example.com/movie.mp4");
  source.SetLabel("Updated title");

  target.UpdateInfo(source);

  EXPECT_EQ("Updated title", target.GetLabel());
  EXPECT_EQ("https://example.com/movie.mp4", target.GetDynPath());
}

TEST(TestFileItem, UpdateInfoTakesADynPathTheSourceActuallyHas)
{
  CFileItem target = MakeResolvedPluginItem();

  CFileItem source = MakeAddonUpdateItem();
  source.SetDynPath("/resolved/replacement.mkv");

  target.UpdateInfo(source);

  EXPECT_EQ("/resolved/replacement.mkv", target.GetDynPath());
}

TEST(TestFileItem, MergeInfoKeepsAResolvedDynPath)
{
  CFileItem target = MakeResolvedPluginItem();

  target.MergeInfo(MakeAddonUpdateItem());

  EXPECT_EQ("/resolved/real-stream.mkv", target.GetDynPath());
}

TEST(TestFileItem, SetFromVideoInfoTagKeepsThePathOfAnItem)
{
  CVideoInfoTag tag;
  tag.m_strFileNameAndPath = "/movies/movie.mkv";

  CFileItem item{"videodb://movies/titles/1", false};
  item.SetFromVideoInfoTag(tag);
  EXPECT_EQ("videodb://movies/titles/1", item.GetPath());
  EXPECT_EQ("/movies/movie.mkv", item.GetDynPath());

  const CFileItem newItem{tag};
  EXPECT_EQ("/movies/movie.mkv", newItem.GetPath());
  EXPECT_FALSE(newItem.IsFolder());
}

TEST(TestFileItem, SetFromSongKeepsThePathOfAnItem)
{
  CSong song;
  song.idSong = 1;
  song.strFileName = "/music/song.mp3";

  CFileItem item{"/music/song.mp3", false};
  item.SetFromSong(song);
  EXPECT_EQ("/music/song.mp3", item.GetPath());

  const CFileItem newItem{song};
  EXPECT_EQ("musicdb://songs/1.mp3", newItem.GetPath());
}

TEST(TestFileItem, GetSubtitleAnchorPathUsesDynPathForRegularFiles)
{
  CFileItem item{"/local/path/video.mkv", false};
  item.SetDynPath("smb://server/share/video.mkv");

  EXPECT_EQ("smb://server/share/video.mkv", item.GetSubtitleAnchorPath());
}

TEST(TestFileItem, GetSubtitleAnchorPathUsesPathForStrmFiles)
{
  CFileItem item{"/local/path/video.strm", false};
  item.SetDynPath("https://example.com/video.m3u8");

  EXPECT_EQ("/local/path/video.strm", item.GetSubtitleAnchorPath());
}

TEST(TestFileItem, GetSubtitleAnchorPathUsesDynPathForPluginStrmRoutes)
{
  CFileItem item{"plugin://plugin.video.example/play/video.strm", false};
  item.SetDynPath("https://example.com/video.m3u8");

  EXPECT_EQ("https://example.com/video.m3u8", item.GetSubtitleAnchorPath());
}

TEST(TestFileItem, TestLabel)
{
  CFileItem item("/local/path/file.txt", "My Item Label");

  EXPECT_EQ("My Item Label", item.GetLabel());
  EXPECT_EQ("/local/path/file.txt", item.GetURL().Get());
  EXPECT_EQ("/local/path/file.txt", item.GetDynURL().Get());
}

TEST(TestFileItem, TestCURLConstructor)
{
  CFileItem folderItem(CURL("/local/path/file.txt"), true);

  EXPECT_EQ("", folderItem.GetLabel());
  EXPECT_EQ("/local/path/file.txt/", folderItem.GetURL().Get());
  EXPECT_EQ("/local/path/file.txt/", folderItem.GetDynURL().Get());

  CFileItem fileItem(CURL("/local/path/file.txt"), false);

  EXPECT_EQ("", fileItem.GetLabel());
  EXPECT_EQ("/local/path/file.txt", fileItem.GetURL().Get());
  EXPECT_EQ("/local/path/file.txt", fileItem.GetDynURL().Get());
}

TEST(TestFileItem, TestAssignment)
{
  CFileItem itemToCopy("/local/path/file.txt", "My Item Label");

  CFileItem item("Alternative Label");
  item = itemToCopy;

  EXPECT_EQ("My Item Label", item.GetLabel());
  EXPECT_EQ("/local/path/file.txt", item.GetURL().Get());
  EXPECT_EQ("/local/path/file.txt", item.GetDynURL().Get());
}

TEST(TestFileItem, VideoTagUnderAnotherPath)
{
  CVideoInfoTag tag;
  tag.m_strTitle = "Movie";
  tag.m_strFileNameAndPath = "/movies/movie.mkv";

  const CFileItem item{"videodb://movies/titles/1", tag};

  EXPECT_EQ("videodb://movies/titles/1", item.GetURL().Get());
  EXPECT_EQ("Movie", item.GetLabel());
  EXPECT_FALSE(item.IsFolder());
  EXPECT_EQ(CFileItem{tag}.GetMimeType(), item.GetMimeType());
  EXPECT_EQ(CFileItem{tag}.GetArt(KODI::ART::TYPE::ICON), item.GetArt(KODI::ART::TYPE::ICON));
  EXPECT_EQ("/movies/movie.mkv", item.GetVideoInfoTag()->m_strFileNameAndPath);
}

TEST(TestFileItem, ArtistUnderAPath)
{
  CArtist artist;
  artist.strArtist = "Artist";

  const CFileItem item{"musicdb://artists/1/", artist};

  EXPECT_EQ("musicdb://artists/1/", item.GetPath());
  EXPECT_EQ("Artist", item.GetLabel());
  EXPECT_TRUE(item.IsFolder());
  EXPECT_EQ("Artist", item.GetMusicInfoTag()->GetArtistString());
}

TEST(TestFileItem, CopyUnderAnotherPath)
{
  CFileItem item("videodb://movies/titles/1", "Movie");
  item.SetDynPath("/movies/movie.mkv");
  item.GetVideoInfoTag()->m_strTitle = "Movie";

  const CFileItem copy{item, "/movies/movie.mkv"};

  EXPECT_EQ("/movies/movie.mkv", copy.GetURL().Get());
  EXPECT_EQ("/movies/movie.mkv", copy.GetDynPath());
  EXPECT_EQ("Movie", copy.GetLabel());
  EXPECT_EQ("Movie", copy.GetVideoInfoTag()->m_strTitle);
  EXPECT_EQ("videodb://movies/titles/1", item.GetPath());
}

TEST(TestFileItem, MimeType)
{
  CFileItem item("http://testdomain.com/api/movies", "Internet Movies List");

  item.FillInMimeType(true);
  EXPECT_EQ("Internet Movies List", item.GetLabel());
  EXPECT_EQ("http://testdomain.com/api/movies", item.GetURL().Get());
  EXPECT_EQ("http://testdomain.com/api/movies", item.GetDynURL().Get());

  item.FillInMimeType(false);
  EXPECT_EQ("Internet Movies List", item.GetLabel());
  EXPECT_EQ("http://testdomain.com/api/movies", item.GetURL().Get());
  EXPECT_EQ("http://testdomain.com/api/movies", item.GetDynURL().Get());
}

namespace
{
// U+2068 FSI / U+2069 PDI: bidi isolation markers emitted by CListFormatter
constexpr std::string_view FSI = "\xE2\x81\xA8";
constexpr std::string_view PDI = "\xE2\x81\xA9";

std::string StripIsolates(std::string s)
{
  for (std::string_view marker : {FSI, PDI})
  {
    size_t pos = 0;
    while ((pos = s.find(marker, pos)) != std::string::npos)
      s.erase(pos, marker.size());
  }
  return s;
}

struct EpisodeLabelTestCase
{
  const char* testName; //!< GTest parameter name (must be [a-zA-Z0-9_]+)
  const char* episodes; //!< value for "episodes" property
  int episodesSpecials; //!< > 0 → set "episodes_specials"; 0 = omit property
  const char* expectedLabel; //!< expected label after stripping isolates
};

CFileItem MakeEpisodeItem()
{
  const auto tag = std::make_unique<CVideoInfoTag>();
  tag->SetMediaType(KODI::MEDIA::TYPE::EPISODE);
  return CFileItem(*tag);
}

// clang-format off
const EpisodeLabelTestCase EpisodeLabelCases[] = {
  // testName                             episodes              specials  expectedLabel
  {"SingleEpisode",                       "S01E01",             0, "Episode 1"},
  {"ContiguousSingleSeasonRange",         "S01E01S01E02S01E03", 0, "Episodes 1-3"},
  {"NonContiguousSingleSeason",           "S01E01S01E03S01E05", 0, "Episode 1, Episode 3, and Episode 5"},
  {"MultipleSeasons_SingleEpisodeEach",   "S01E05S02E01",       0, "Season 1 Episode 5 and Season 2 Episode 1"},
  {"MultipleSeasons_RangeInFirstSeason",  "S01E05S01E06S02E01", 0, "Season 1 Episodes 5-6 and Season 2 Episode 1"},
  {"SpecialsOnly",                        "",                   3, "Specials"},
  {"MixedEpisodesAndSpecials",            "S01E01S01E02",       2, "Episodes 1-2 and Specials"},
  {"ThreeSegmentList",                    "S01E01S02E01S03E01", 0, "Season 1 Episode 1, Season 2 Episode 1, and Season 3 Episode 1"},
};
// clang-format on

class TestFileItemEpisodeLabel : public Test, public WithParamInterface<EpisodeLabelTestCase>
{
protected:
  void SetUp() override
  {
    ASSERT_TRUE(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Load(
        KODI::LANGUAGE::CLanguageLoader::GetLanguagePath(), "resource.language.en_gb"));
  }

  void TearDown() override { CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Clear(); }
};
} // namespace

TEST_P(TestFileItemEpisodeLabel, FormatsCorrectly)
{
  const EpisodeLabelTestCase& tc = GetParam();

  CFileItem source = MakeEpisodeItem();
  source.SetProperty("episodes", tc.episodes);
  if (tc.episodesSpecials > 0)
    source.SetProperty("episodes_specials", tc.episodesSpecials);

  CFileItem target = MakeEpisodeItem();
  target.UpdateInfo(source, /*replaceLabels=*/true, MultipleEpisodes::GROUP_MULTIPLE_EPISODES);

  EXPECT_EQ(tc.expectedLabel, StripIsolates(target.GetLabel()));
}

INSTANTIATE_TEST_SUITE_P(EpisodeLabel,
                         TestFileItemEpisodeLabel,
                         ValuesIn(EpisodeLabelCases),
                         [](const testing::TestParamInfo<EpisodeLabelTestCase>& info)
                         { return info.param.testName; });

TEST(TestFileItemList, StackRecordsWhatItsPartsAre)
{
  // Nothing is read from disc here: a part naming a disc structure stacks on its label alone
  const auto digestOf = [](const CDateTime& firstDate, int64_t firstSize,
                           const CDateTime& secondDate, int64_t secondSize)
  {
    CFileItemList items(R"(D:\Movies\)");
    for (const auto& [name, date, size] : {std::tuple{"movie_part1", firstDate, firstSize},
                                           std::tuple{"movie_part2", secondDate, secondSize}})
    {
      auto item = std::make_shared<CFileItem>(
          std::string{R"(D:\Movies\)"} + name + R"(\VIDEO_TS.IFO)", false);
      item->SetLabel(name);
      item->SetDateTime(date);
      item->SetSize(size);
      items.Add(std::move(item));
    }
    items.Stack();

    EXPECT_EQ(items.Size(), 1);
    return items.Size() == 1 ? items[0]->GetProperty(PROPERTY_STACK_DIGEST).asString() : "";
  };

  const CDateTime older{2020, 1, 1, 0, 0, 0};
  const CDateTime middle{2023, 1, 1, 0, 0, 0};
  const CDateTime newer{2026, 1, 1, 0, 0, 0};

  const std::string stack{digestOf(newer, 100, older, 100)};
  EXPECT_FALSE(stack.empty());

  // the same parts always describe the same stack
  EXPECT_EQ(digestOf(newer, 100, older, 100), stack);

  // the stack takes the date and the total size of its first part, so neither a part that has
  // changed without becoming the newest..
  EXPECT_NE(digestOf(newer, 100, middle, 100), stack);

  // ..nor one that has changed without altering the total may look the same
  EXPECT_NE(digestOf(newer, 90, older, 110), stack);

  // a change to the first part is of course seen as well
  EXPECT_NE(digestOf(middle, 100, older, 100), stack);
}

TEST(TestFileItemList, StackKeepsThePathsOfItsParts)
{
  CFileItemList items(R"(D:\Movies\)");
  for (const char* name : {"movie_part1", "movie_part2"})
  {
    auto item{std::make_shared<CFileItem>(std::string{R"(D:\Movies\)"} + name + R"(\VIDEO_TS.IFO)",
                                          false)};
    item->SetLabel(name);
    items.Add(std::move(item));
  }
  const auto firstPart{items[0]};
  const std::string firstPath{firstPart->GetPath()};

  items.Stack();

  ASSERT_EQ(1, items.Size());
  EXPECT_TRUE(URIUtils::IsStack(items[0]->GetPath()));
  EXPECT_EQ(firstPath, firstPart->GetPath());
}

TEST(TestFileItemList, StackSkipsUnchangedFolders)
{
  std::error_code ec;
  const std::string tempPath = KODI::PLATFORM::FILESYSTEM::create_temp_directory(ec);
  EXPECT_FALSE(ec);
  std::string moviePath = URIUtils::AddFileToFolder(tempPath, "movie");
  EXPECT_TRUE(CUtil::CreateDirectoryEx(moviePath));
  {
    std::ofstream of(URIUtils::AddFileToFolder(moviePath, "VIDEO_TS.IFO"));
  }
  URIUtils::AddSlashAtEnd(moviePath);

  {
    // a disc structure folder is converted to a file item
    // (the list needs a path or Stack() bails out as a virtual directory root)
    CFileItemList items(tempPath);
    items.Add(std::make_shared<CFileItem>(moviePath, true));
    items.Stack();
    EXPECT_FALSE(items[0]->IsFolder());
  }
  {
    // unless it is marked unchanged by the library scanner
    CFileItemList items(tempPath);
    const auto folder = std::make_shared<CFileItem>(moviePath, true);
    folder->SetProperty(PROPERTY_UNCHANGED, true);
    items.Add(folder);
    items.Stack();
    EXPECT_TRUE(items[0]->IsFolder());
  }

  XFILE::CDirectory::RemoveRecursive(tempPath);
}

TEST(TestFileItemList, UpdateItemLeavesTheParentFolderItemAlone)
{
  CFileItemList items("musicdb://artists/1/2/");
  auto parent{std::make_shared<CFileItem>("musicdb://artists/1/", true)};
  parent->SetLabel("..");
  items.Add(parent);

  CFileItem artist{"musicdb://artists/1/", true};
  artist.SetLabel("Artist");

  EXPECT_FALSE(items.UpdateItem(&artist));
  EXPECT_EQ("..", parent->GetLabel());
}

TEST(TestFileItemList, AssignKeepsTheListsOwnArt)
{
  // A directory provider can describe what is being browsed with art on the
  // list itself; xbmcplugin.setPluginFanart() is one
  CFileItemList source("plugin://plugin.test/");
  source.SetArt("fanart", "special://temp/fanart.jpg");
  source.Add(std::make_shared<CFileItem>("item"));

  CFileItemList assigned;
  assigned.Assign(source);
  EXPECT_EQ(assigned.GetArt("fanart"), "special://temp/fanart.jpg");

  CFileItemList appended;
  appended.Assign(source, true);
  EXPECT_EQ(appended.GetArt("fanart"), "special://temp/fanart.jpg");
}

namespace
{
constexpr const char* DISC{"/movies/disc.iso"};
constexpr const char* PLAYLIST_1{
    "bluray://udf%3a%2f%2f%2fmovies%2fdisc.iso%2f/BDMV/PLAYLIST/00001.mpls"};
constexpr const char* PLAYLIST_2{
    "bluray://udf%3a%2f%2f%2fmovies%2fdisc.iso%2f/BDMV/PLAYLIST/00002.mpls"};

CFileItem MakeItem(const std::string& path, const std::string& dynPath = "")
{
  CFileItem item(path, false);
  if (!dynPath.empty())
    item.SetDynPath(dynPath);
  return item;
}

CFileItem MakeLibraryItem(const std::string& path,
                          const std::string& dynPath,
                          int dbId,
                          KODI::MEDIA::TYPE type = KODI::MEDIA::TYPE::EPISODE,
                          int fileId = -1,
                          bool hasVersions = false)
{
  CFileItem item{MakeItem(path, dynPath)};
  CVideoInfoTag* tag{item.GetVideoInfoTag()};
  tag->m_iDbId = dbId;
  tag->SetMediaType(type);
  tag->m_iFileId = fileId;
  tag->SetHasVideoVersions(hasVersions);
  return item;
}

bool Same(const CFileItem& a, const CFileItem& b)
{
  return a.IsSamePath(&b);
}
} // namespace

TEST(TestFileItemIsSamePath, PlainPaths)
{
  EXPECT_TRUE(Same(MakeItem("/a.mkv"), MakeItem("/a.mkv")));
  EXPECT_FALSE(Same(MakeItem("/a.mkv"), MakeItem("/b.mkv")));
  EXPECT_FALSE(Same(MakeItem(""), MakeItem("")));
  EXPECT_FALSE(MakeItem("/a.mkv").IsSamePath(nullptr));
}

TEST(TestFileItemIsSamePath, StackPartsAreToldApartByStart)
{
  CFileItem part1{MakeItem("/a.mkv")};
  part1.SetProperty("item_start", 0);
  CFileItem part2{MakeItem("/a.mkv")};
  part2.SetProperty("item_start", 3600);

  EXPECT_TRUE(Same(part1, part1));
  EXPECT_FALSE(Same(part1, part2));
}

TEST(TestFileItemIsSamePath, BlurayPlaylistsWithoutLibraryIdentity)
{
  EXPECT_TRUE(Same(MakeItem(DISC, PLAYLIST_1), MakeItem(DISC, PLAYLIST_1)));
  EXPECT_FALSE(Same(MakeItem(DISC, PLAYLIST_1), MakeItem(DISC, PLAYLIST_2)));
  // An unresolved disc is not the same as a playlist on it
  EXPECT_FALSE(Same(MakeItem(DISC), MakeItem(DISC, PLAYLIST_1)));
}

// A library item whose playlist has been changed is still the same item, so that lists holding
// the old playlist can be updated
TEST(TestFileItemIsSamePath, BlurayLibraryItemMatchesAcrossPlaylistChange)
{
  const CFileItem before{MakeLibraryItem(DISC, PLAYLIST_1, 7)};
  const CFileItem after{MakeLibraryItem(DISC, PLAYLIST_2, 7)};
  EXPECT_TRUE(Same(before, after));

  // The disc itself, not yet resolved, is also the same item
  EXPECT_TRUE(Same(MakeLibraryItem(DISC, "", 7), after));
}

TEST(TestFileItemIsSamePath, BlurayDifferentEpisodesOnOneDiscDiffer)
{
  EXPECT_FALSE(Same(MakeLibraryItem(DISC, PLAYLIST_1, 7), MakeLibraryItem(DISC, PLAYLIST_1, 8)));
  EXPECT_FALSE(Same(MakeLibraryItem(DISC, PLAYLIST_1, 7), MakeLibraryItem(DISC, PLAYLIST_2, 8)));
  EXPECT_FALSE(Same(MakeLibraryItem(DISC, PLAYLIST_1, 7, KODI::MEDIA::TYPE::EPISODE),
                    MakeLibraryItem(DISC, PLAYLIST_1, 7, KODI::MEDIA::TYPE::MOVIE)));
}

TEST(TestFileItemIsSamePath, BlurayMovieVersionsAreToldApartByFile)
{
  const CFileItem theatrical{MakeLibraryItem(DISC, PLAYLIST_1, 3, KODI::MEDIA::TYPE::MOVIE, 10, true)};
  const CFileItem extended{MakeLibraryItem(DISC, PLAYLIST_2, 3, KODI::MEDIA::TYPE::MOVIE, 11, true)};
  const CFileItem theatricalMoved{MakeLibraryItem(DISC, PLAYLIST_2, 3, KODI::MEDIA::TYPE::MOVIE, 10, true)};

  EXPECT_FALSE(Same(theatrical, extended));
  EXPECT_TRUE(Same(theatrical, theatricalMoved));
}

// Replacing a version's file gives it a new file id, so an update for it names the file it replaced
TEST(TestFileItemIsSamePath, BlurayMovieVersionMatchesAcrossReplacedFile)
{
  const CFileItem queued{MakeLibraryItem(DISC, PLAYLIST_1, 3, KODI::MEDIA::TYPE::MOVIE, 10, true)};
  CFileItem update{MakeLibraryItem(DISC, PLAYLIST_2, 3, KODI::MEDIA::TYPE::MOVIE, 12, true)};
  EXPECT_FALSE(Same(queued, update));

  update.SetProperty("replaced_file_id", 10);
  EXPECT_TRUE(Same(queued, update));
  EXPECT_TRUE(Same(update, queued));

  // Another version of the movie is still not it
  const CFileItem other{MakeLibraryItem(DISC, PLAYLIST_1, 3, KODI::MEDIA::TYPE::MOVIE, 11, true)};
  EXPECT_FALSE(Same(other, update));
}

// Items listed by the version manager are typed as versions and carry the file id as their db id
TEST(TestFileItemIsSamePath, VersionTypedItemMatchesAcrossReplacedFile)
{
  const CFileItem listed{MakeLibraryItem(DISC, PLAYLIST_1, 10, KODI::MEDIA::TYPE::VIDEO_VERSION, 10)};
  CFileItem update{MakeLibraryItem(DISC, PLAYLIST_2, 12, KODI::MEDIA::TYPE::VIDEO_VERSION, 12)};
  EXPECT_FALSE(Same(listed, update));

  update.SetProperty("replaced_file_id", 10);
  EXPECT_TRUE(Same(listed, update));
  EXPECT_TRUE(Same(update, listed));

  const CFileItem other{MakeLibraryItem(DISC, PLAYLIST_1, 11, KODI::MEDIA::TYPE::VIDEO_VERSION, 11)};
  EXPECT_FALSE(Same(other, update));
}

TEST(TestFileItemIsSamePath, VersionTypeFolderIsNotAnAsset)
{
  const CFileItem folder{
      MakeLibraryItem("videodb://movies/videoversions/10", "", 10, KODI::MEDIA::TYPE::VIDEO_VERSION)};
  CFileItem update{MakeLibraryItem(DISC, PLAYLIST_2, 12, KODI::MEDIA::TYPE::VIDEO_VERSION, 12)};
  update.SetProperty("replaced_file_id", 10);
  EXPECT_FALSE(Same(folder, update));
  EXPECT_FALSE(Same(update, folder));

  const CFileItem sameFolder{
      MakeLibraryItem("videodb://movies/videoversions/10/", "", 10, KODI::MEDIA::TYPE::VIDEO_VERSION)};
  EXPECT_TRUE(Same(folder, sameFolder));
}

TEST(TestFileItemIsSamePath, BlurayFallsBackToPlaylistWhenOneSideHasNoIdentity)
{
  const CFileItem library{MakeLibraryItem(DISC, PLAYLIST_1, 7)};
  EXPECT_TRUE(Same(library, MakeItem(DISC, PLAYLIST_1)));
  EXPECT_FALSE(Same(library, MakeItem(DISC, PLAYLIST_2)));
}

TEST(TestFileItemIsSamePath, LibraryIdentityAcrossDifferentPaths)
{
  EXPECT_TRUE(Same(MakeLibraryItem("/a.mkv", "", 7), MakeLibraryItem("/b.mkv", "", 7)));
  EXPECT_FALSE(Same(MakeLibraryItem("/a.mkv", "", 7), MakeLibraryItem("/b.mkv", "", 8)));
  EXPECT_FALSE(Same(MakeLibraryItem("/a.mkv", "", 7, KODI::MEDIA::TYPE::EPISODE),
                    MakeLibraryItem("/b.mkv", "", 7, KODI::MEDIA::TYPE::MOVIE)));
}

TEST(TestFileItemIsSamePath, VideoDbItemResolvesThroughItsFile)
{
  CFileItem dbItem{MakeItem("videodb://tvshows/titles/1/1/5")};
  dbItem.GetVideoInfoTag()->SetFileNameAndPath("/shows/s01e05.mkv");

  EXPECT_TRUE(Same(dbItem, MakeItem("/shows/s01e05.mkv")));
  EXPECT_TRUE(Same(MakeItem("/shows/s01e05.mkv"), dbItem));
  EXPECT_FALSE(Same(dbItem, MakeItem("/shows/s01e06.mkv")));
}

TEST(TestFileItemIsSamePath, MusicDbItemResolvesThroughItsFile)
{
  CFileItem dbItem{MakeItem("musicdb://songs/12")};
  dbItem.GetMusicInfoTag()->SetURL("/music/a.mp3");

  EXPECT_TRUE(Same(dbItem, MakeItem("/music/a.mp3")));
  EXPECT_TRUE(Same(MakeItem("/music/a.mp3"), dbItem));
  EXPECT_FALSE(Same(dbItem, MakeItem("/music/b.mp3")));
}

TEST(TestFileItemIsSamePath, AResolvedDiscIsTheDiscItWasResolvedFrom)
{
  const std::string playlist{"bluray://disc/BDMV/PLAYLIST/00800.mpls"};
  CFileItem resolved{
      MakeLibraryItem("videodb://movies/titles/1", playlist, 1, KODI::MEDIA::TYPE::MOVIE)};
  resolved.GetVideoInfoTag()->SetFileNameAndPath(playlist);
  resolved.SetProperty(KODI::ITEM::PROPERTY::UNRESOLVED_PATH, "/movies/Film.iso");

  EXPECT_TRUE(Same(MakeItem("/movies/Film.iso"), resolved));
  EXPECT_FALSE(Same(MakeItem("/movies/Other.iso"), resolved));
}

TEST(TestFileItemIsSamePath, AResolvedAddonItemIsNotTheDiscItWasResolvedFrom)
{
  CFileItem resolved{
      MakeItem("plugin://plugin.video.test/play/1", "bluray://disc/BDMV/PLAYLIST/00800.mpls")};
  resolved.SetProperty(KODI::ITEM::PROPERTY::UNRESOLVED_PATH, "/movies/Film.iso");

  EXPECT_FALSE(Same(MakeItem("/movies/Film.iso"), resolved));
  EXPECT_FALSE(Same(resolved, MakeItem("/movies/Film.iso")));
}

TEST(TestFileItemList, AddSortMethodLeavesTheSortOrderToTheView)
{
  CFileItemList items;
  items.AddSortMethod(SortBy::DATE, 552, LABEL_MASKS());
  items.AddSortMethod(SortBy::LABEL, SortAttributeNone, 551, LABEL_MASKS());

  const auto& details = items.GetSortDetails();
  ASSERT_EQ(2u, details.size());
  for (const auto& sort : details)
    EXPECT_EQ(SortOrder::NONE, sort.m_sortDescription.sortOrder);
}

TEST(TestFileItemList, UpdateItemWithANewPathGivesTheItemThePath)
{
  CFileItemList items("/movies/");
  items.SetFastLookup(true);
  const auto listed{std::make_shared<CFileItem>("/movies/a.mkv", false)};
  listed->SetLabel("Old");
  items.Add(listed);

  CFileItem updated{"/movies/a.mkv", false};
  updated.SetLabel("New");

  EXPECT_TRUE(items.UpdateItem(&updated, true, "/movies/b.mkv"));
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(listed, items[0]);
  EXPECT_EQ("/movies/b.mkv", listed->GetPath());
  EXPECT_EQ("New", listed->GetLabel());
  EXPECT_TRUE(items.Contains("/movies/b.mkv"));
  EXPECT_FALSE(items.Contains("/movies/a.mkv"));
}

TEST(TestFileItemList, UpdateItemWithANewPathStillFindsAnotherItemWithTheOldPath)
{
  CFileItemList items("/movies/");
  items.SetFastLookup(true);
  items.Add(std::make_shared<CFileItem>("/movies/a.mkv", false));
  const auto other{std::make_shared<CFileItem>("/movies/a.mkv", false)};
  items.Add(other);

  const CFileItem updated{"/movies/a.mkv", false};

  EXPECT_TRUE(items.UpdateItem(&updated, true, "/movies/b.mkv"));
  EXPECT_EQ(other, items.Get("/movies/a.mkv"));
  EXPECT_TRUE(items.Contains("/movies/b.mkv"));
}

TEST(TestFileItemList, UpdateItemWithANewPathKeepsThePathOfAnItemListedUnderAnotherPath)
{
  CVideoInfoTag tag;
  tag.SetMediaType(KODI::MEDIA::TYPE::MOVIE);
  tag.m_iDbId = 1;
  tag.m_iFileId = 1;
  CFileItemList items("videodb://movies/titles/");
  const auto listed{std::make_shared<CFileItem>("videodb://movies/titles/1", false)};
  *listed->GetVideoInfoTag() = tag;
  listed->SetLabel("Old");
  items.Add(listed);

  CFileItem updated{"/movies/a.iso/BDMV/PLAYLIST/00000.mpls", false};
  *updated.GetVideoInfoTag() = tag;
  updated.SetLabel("New");

  EXPECT_TRUE(items.UpdateItem(&updated, true, "/movies/a.iso"));
  EXPECT_EQ(listed, items[0]);
  EXPECT_EQ("videodb://movies/titles/1", listed->GetPath());
  EXPECT_EQ("New", listed->GetLabel());
}
