/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/RegExp.h"
#include "utils/URIUtils.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{

// A disc's own file and the bluray:// path of one of its playlists answer the same.
struct DiscCase
{
  const char* file;
  const char* playlist;
  const char* expected;
};

struct PathCase
{
  const char* path;
  const char* expected;
};

const PathCase RemoveDiscPathCases[] = {
    {"smb://somepath/Movie/BDMV/index.bdmv", "smb://somepath/Movie/"},
    {"smb://somepath/Movie/VIDEO_TS/VIDEO_TS.IFO", "smb://somepath/Movie/"},
    // A disc file directly in the movie folder has no trailing slash
    {"smb://somepath/Movie/VIDEO_TS.IFO", "smb://somepath/Movie"},
    {"smb://somepath/Movie/movie.mkv", ""},
};

const DiscCase GetDiscBaseCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "/somepath/path/"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "/somepath/path/movie.iso"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     "D:\\Movies\\"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "D:\\Movies\\movie.iso"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", "\\\\Server\\Movies\\"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "\\\\Server\\Movies\\movie.iso"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", "smb://somepath/path/"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     "smb://somepath/path/movie.iso"},
};

const DiscCase GetDiscBasePathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "/somepath/path/"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "/somepath/path/"},
    {"/somepath/path/movie.mkv", nullptr, "/somepath/path/"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     "D:\\Movies\\"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "D:\\Movies\\"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", "\\\\Server\\Movies\\"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "\\\\Server\\Movies\\"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", "smb://somepath/path/"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     "smb://somepath/path/"},
};

const PathCase GetDiscFileCases[] = {
    {"bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", "/somepath/path/BDMV/index.bdmv"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "/somepath/path/movie.iso"},
    {"bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", "D:\\Movies\\BDMV\\index.bdmv"},
    {"bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "D:\\Movies\\movie.iso"},
    {"bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     "\\\\Server\\Movies\\BDMV\\index.bdmv"},
    {"dvd://%2fsomepath%2fpath%2f/title/01", "/somepath/path/VIDEO_TS/VIDEO_TS.IFO"},
    {"dvd://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/title/01",
     "/somepath/path/movie.iso"},
    {"dvd://D%3a%5cMovies%5c/title/01", "D:\\Movies\\VIDEO_TS\\VIDEO_TS.IFO"},
    // Without a disc in its host a dvd:// url names the drive, not a disc file
    {"dvd://1", ""},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "\\\\Server\\Movies\\movie.iso"},
    {"bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "smb://somepath/path/BDMV/index.bdmv"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     "smb://somepath/path/movie.iso"},
};

const PathCase GetDiscImageRootCases[] = {
    // As the library stores an image on a share
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fmovie.iso%2f/menu",
     "smb://host/share/movie.iso"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "01743.mpls",
     "smb://host/share/movie.iso"},
    {"dvd://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fmovie.iso%2f/title/01",
     "smb://host/share/movie.iso"},
    // As the host itself
    {"bluray://smb%3a%2f%2fhost%2fshare%2fmovie.iso/BDMV/PLAYLIST/00800.mpls",
     "smb://host/share/movie.iso"},
    // A folder inside an image, and one on a share
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fmovie.iso%2fDisc1%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     ""},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fDisc%2f/BDMV/PLAYLIST/00800.mpls",
     ""},
    {"dvd://smb%3a%2f%2fhost%2fshare%2fDisc%2f/title/01", ""},
    // Not disc urls
    {"smb://host/share/movie.iso", ""},
    {"dvd://1", ""},
};

const PathCase GetDiscUnderlyingFileCases[] = {
    {"bluray://%2fsomepath%2fpath%2f/file.ext", "/somepath/path/file.ext"},
    {"bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/file.ext",
     "udf://%2fsomepath%2fpath%2fmovie.iso/file.ext"},
    {"bluray://D%3a%5cMovies%5c/file.ext", "D:\\Movies\\file.ext"},
    {"bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/file.ext",
     "udf://D%3a%5cMovies%5cmovie.iso/file.ext"},
    {"bluray://%5c%5cServer%5cMovies%5c/file.ext", "\\\\Server\\Movies\\file.ext"},
    {"bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/file.ext",
     "udf://%5c%5cServer%5cMovies%5cmovie.iso/file.ext"},
    {"bluray://smb%3a%2f%2fsomepath%2fpath%2f/file.ext", "smb://somepath/path/file.ext"},
    {"bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/file.ext",
     "udf://smb%3a%2f%2fsomepath%2fpath%2fmovie.iso/file.ext"},
};

using ImageDisc = URIUtils::ImageDisc;

struct DiscRootCase
{
  const char* path;
  ImageDisc imageDisc;
  const char* expected;
};

// Each leads back to its path with GetDiscFile()
const DiscRootCase GetDiscPathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", ImageDisc::BLURAY, "bluray://%2fsomepath%2fpath%2f/"},
    {"/somepath/path/VIDEO_TS/VIDEO_TS.IFO", ImageDisc::BLURAY, "dvd://%2fsomepath%2fpath%2f/"},
    {"D:\\Movies\\VIDEO_TS\\VIDEO_TS.IFO", ImageDisc::BLURAY, "dvd://D%3a%5cMovies%5c/"},
    {"smb://somepath/path/VIDEO_TS/VIDEO_TS.IFO", ImageDisc::BLURAY,
     "dvd://smb%3a%2f%2fsomepath%2fpath%2f/"},
    // An image's path doesn't tell which disc it holds
    {"/somepath/path/movie.iso", ImageDisc::BLURAY,
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/"},
    {"/somepath/path/movie.iso", ImageDisc::DVD,
     "dvd://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/"},
    {"D:\\Movies\\movie.iso", ImageDisc::DVD,
     "dvd://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/"},
    {"smb://somepath/path/movie.iso", ImageDisc::DVD,
     "dvd://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/"},
};

struct BlurayTitlesCase
{
  const char* file;
  const char* playlist;
  URIUtils::GetAllTitles titles;
  URIUtils::AllTitlesOptions options;
  const char* expected;
};

using Titles = URIUtils::GetAllTitles;
using Options = URIUtils::AllTitlesOptions;

const BlurayTitlesCase GetDiscTitlesPathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::MOVIES, "bluray://%2fsomepath%2fpath%2f/root/titles"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::MOVIES,
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::MOVIES, "bluray://D%3a%5cMovies%5c/root/titles"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::MOVIES,
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/root/titles"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", Titles::LONG, Options::MOVIES,
     "bluray://%5c%5cServer%5cMovies%5c/root/titles"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::MOVIES,
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/root/titles"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", Titles::LONG,
     Options::MOVIES, "bluray://smb%3a%2f%2fsomepath%2fpath%2f/root/titles"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     Titles::LONG, Options::MOVIES,
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles"},

    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::MOVIES, "bluray://%2fsomepath%2fpath%2f/root/titles/all"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::MOVIES,
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles/all"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::MOVIES, "bluray://D%3a%5cMovies%5c/root/titles/all"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::MOVIES,
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/root/titles/all"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", Titles::ALL, Options::MOVIES,
     "bluray://%5c%5cServer%5cMovies%5c/root/titles/all"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::MOVIES,
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/root/titles/all"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", Titles::ALL,
     Options::MOVIES, "bluray://smb%3a%2f%2fsomepath%2fpath%2f/root/titles/all"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     Titles::ALL, Options::MOVIES,
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles/all"},

    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::EPISODES, "bluray://%2fsomepath%2fpath%2f/root/titles/episodes"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::EPISODES,
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles/episodes"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::EPISODES, "bluray://D%3a%5cMovies%5c/root/titles/episodes"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::EPISODES,
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/root/titles/episodes"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", Titles::LONG, Options::EPISODES,
     "bluray://%5c%5cServer%5cMovies%5c/root/titles/episodes"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::LONG, Options::EPISODES,
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/root/titles/episodes"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", Titles::LONG,
     Options::EPISODES, "bluray://smb%3a%2f%2fsomepath%2fpath%2f/root/titles/episodes"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     Titles::LONG, Options::EPISODES,
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles/"
     "episodes"},

    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::EPISODES, "bluray://%2fsomepath%2fpath%2f/root/titles/episodes/all"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::EPISODES,
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles/episodes/all"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::EPISODES, "bluray://D%3a%5cMovies%5c/root/titles/episodes/all"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::EPISODES,
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/root/titles/episodes/all"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls", Titles::ALL, Options::EPISODES,
     "bluray://%5c%5cServer%5cMovies%5c/root/titles/episodes/all"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     Titles::ALL, Options::EPISODES,
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/root/titles/episodes/all"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls", Titles::ALL,
     Options::EPISODES, "bluray://smb%3a%2f%2fsomepath%2fpath%2f/root/titles/episodes/all"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     Titles::ALL, Options::EPISODES,
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/root/titles/"
     "episodes/all"},
};

const DiscCase GetDiscEpisodePathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://%2fsomepath%2fpath%2f/root/episode/3/4"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/root/episode/3/4"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     "bluray://D%3a%5cMovies%5c/root/episode/3/4"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/root/episode/3/4"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls",
     "bluray://%5c%5cServer%5cMovies%5c/root/episode/3/4"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/root/episode/3/4"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/root/episode/3/4"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/root/episode/3/4"},
};

const DiscCase GetDiscExtraTitlesPathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://%2fsomepath%2fpath%2f/root/extras/titles"},
};

const DiscCase GetDiscExtrasPathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls",
     "bluray://%2fsomepath%2fpath%2f/root/extras"},
    {"D:\\Movies\\BDMV\\index.bdmv", nullptr, "bluray://D%3a%5cMovies%5c/root/extras"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/root/extras"},
};

struct BlurayPlaylistCase
{
  const char* file;
  const char* playlistFolder;
  const char* playlist;
};

const BlurayPlaylistCase GetBlurayPlaylistPathCases[] = {
    {"/somepath/path/BDMV/index.bdmv", "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/",
     "bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls"},
    {"/somepath/path/movie.iso",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/",
     "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/00800.mpls"},
    {"D:\\Movies\\BDMV\\index.bdmv", "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/",
     "bluray://D%3a%5cMovies%5c/BDMV/PLAYLIST/00800.mpls"},
    {"D:\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/",
     "bluray://udf%3a%2f%2fD%253a%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls"},
    {"\\\\Server\\Movies\\BDMV\\index.bdmv", "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/",
     "bluray://%5c%5cServer%5cMovies%5c/BDMV/PLAYLIST/00800.mpls"},
    {"\\\\Server\\Movies\\movie.iso",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/",
     "bluray://udf%3a%2f%2f%255c%255cServer%255cMovies%255cmovie.iso%2f/BDMV/PLAYLIST/00800.mpls"},
    {"smb://somepath/path/BDMV/index.bdmv",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/",
     "bluray://smb%3a%2f%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls"},
    {"smb://somepath/path/movie.iso",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/",
     "bluray://udf%3a%2f%2fsmb%253a%252f%252fsomepath%252fpath%252fmovie.iso%2f/BDMV/PLAYLIST/"
     "00800.mpls"},
};

struct PartNumberCase
{
  const char* title;
  int position;
};

const PartNumberCase PartNumberCases[] = {
    {"Movie (Disc 1)", 5},
    {"Movie-(Disk 100)", 5},
    {"Movie", -1},
};

} // namespace

TEST(TestURIUtilsDiscPaths, ADvdUrlNamesTheDiscInItsHost)
{
  const CURL url{"dvd://D%3a%5cMovies%5c/root/episode/1/2?duration=1800"};
  EXPECT_EQ("D:\\Movies\\", url.GetHostName());
  EXPECT_EQ("root/episode/1/2", url.GetFileName());
  EXPECT_EQ("1800", url.GetOption("duration"));
  EXPECT_EQ("dvd://D%3a%5cMovies%5c/root/episode/1/2?duration=1800", url.Get());

  // Without a disc it names the first drive, as it always has
  EXPECT_EQ("1", CURL{"dvd://1"}.GetHostName());
  EXPECT_EQ("dvd://1/", CURL{"dvd://1"}.Get());
}

TEST(TestURIUtilsDiscPaths, IsDiscMenuPath)
{
  EXPECT_TRUE(URIUtils::IsDiscMenuPath("bluray://%2fsomepath%2fpath%2f/menu"));
  EXPECT_TRUE(URIUtils::IsDiscMenuPath(
      "bluray://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/menu"));
  EXPECT_FALSE(URIUtils::IsDiscMenuPath("bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls"));
  EXPECT_FALSE(URIUtils::IsDiscMenuPath("/somepath/path/menu"));
}

TEST(TestURIUtilsDiscPaths, IsRemovableDiscPath)
{
  EXPECT_TRUE(
      URIUtils::IsRemovableDiscPath("bluray://removable%3a%2f%2fFILM_1234/BDMV/index.bdmv"));
  EXPECT_TRUE(URIUtils::IsRemovableDiscPath(
      "bluray://removable%3a%2f%2fFILM_1234/BDMV/PLAYLIST/00800.mpls"));
  EXPECT_FALSE(
      URIUtils::IsRemovableDiscPath("bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls"));
  EXPECT_FALSE(URIUtils::IsRemovableDiscPath("removable://FILM_1234"));
}

TEST(TestURIUtilsDiscPaths, RemoveDiscPath)
{
  for (const auto& [path, expected] : RemoveDiscPathCases)
  {
    EXPECT_EQ(expected, URIUtils::RemoveDiscPath(path)) << path;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscBase)
{
  for (const auto& [file, playlist, expected] : GetDiscBaseCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscBase(file)) << file;
    EXPECT_EQ(expected, URIUtils::GetDiscBase(playlist)) << playlist;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscBasePath)
{
  for (const auto& [file, playlist, expected] : GetDiscBasePathCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscBasePath(file)) << file;
    if (playlist)
    {
      EXPECT_EQ(expected, URIUtils::GetDiscBasePath(playlist)) << playlist;
    }
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscFile)
{
  for (const auto& [playlist, expected] : GetDiscFileCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscFile(playlist)) << playlist;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscImageRoot)
{
  for (const auto& [path, expected] : GetDiscImageRootCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscImageRoot(path)) << path;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscUnderlyingFile)
{
  for (const auto& [path, expected] : GetDiscUnderlyingFileCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscUnderlyingFile(CURL{path})) << path;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscPath)
{
  for (const auto& [path, imageDisc, expected] : GetDiscPathCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscPath(path, imageDisc)) << path;
    EXPECT_EQ(path, URIUtils::GetDiscFile(expected)) << expected;
    // The root of a disc url is the disc's already, whatever an image would hold
    EXPECT_EQ(expected, URIUtils::GetDiscPath(expected, ImageDisc::BLURAY)) << expected;
    EXPECT_EQ(expected, URIUtils::GetDiscPath(expected, ImageDisc::DVD)) << expected;
  }

  EXPECT_EQ("dvd://%2fsomepath%2fpath%2f/",
            URIUtils::GetDiscPath("dvd://%2fsomepath%2fpath%2f/title/01"));
  EXPECT_EQ("bluray://%2fsomepath%2fpath%2f/",
            URIUtils::GetDiscPath("bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/00800.mpls"));

  // A dvd:// url couldn't lead back to these
  EXPECT_EQ("", URIUtils::GetDiscPath("/somepath/path/VIDEO_TS.IFO"));
  EXPECT_EQ("", URIUtils::GetDiscPath("/somepath/path/VIDEO_TS/VTS_01_0.IFO"));

  EXPECT_EQ("", URIUtils::GetDiscPath("dvd://1"));
  EXPECT_EQ("", URIUtils::GetDiscPath("/somepath/path/movie.mkv"));
  EXPECT_EQ("", URIUtils::GetDiscPath("stack:///somepath/cd1.iso , /somepath/cd2.iso"));
}

// The paths on a disc keep to the disc url they are given
TEST(TestURIUtilsDiscPaths, PathsOnADvd)
{
  const std::string dvd{URIUtils::GetDiscPath("/somepath/path/movie.iso", ImageDisc::DVD)};
  EXPECT_EQ(dvd + "menu", URIUtils::GetDiscMenuPath(dvd));
  EXPECT_EQ(dvd + "root/main", URIUtils::GetDiscMainTitlePath(dvd));
  EXPECT_EQ(dvd + "root/titles", URIUtils::GetDiscTitlesPath(dvd));
  EXPECT_EQ(dvd + "root/episode/3/4", URIUtils::GetDiscEpisodePath(dvd, 3, 4));
  EXPECT_EQ("dvd://%2fsomepath%2fpath%2f/menu",
            URIUtils::GetDiscMenuPath("/somepath/path/VIDEO_TS/VIDEO_TS.IFO"));

  EXPECT_EQ(dvd + "title/", URIUtils::GetDiscTitlePath(dvd));
  EXPECT_EQ(dvd + "title/01", URIUtils::GetDiscTitlePath(dvd, 1));
  EXPECT_EQ(dvd + "title/12", URIUtils::GetDiscTitlePath(dvd + "title/01", 12));
  EXPECT_EQ("dvd://%2fsomepath%2fpath%2f/title/99",
            URIUtils::GetDiscTitlePath("/somepath/path/VIDEO_TS/VIDEO_TS.IFO", 99));

  // The database keeps a title's url as the folder holding the titles and the file in it
  std::string folder;
  std::string file;
  URIUtils::Split(dvd + "title/01", folder, file);
  EXPECT_EQ(URIUtils::GetDiscTitlePath(dvd), folder);
  EXPECT_EQ("01", file);
}

// Those of an image are of either disc, as it isn't opened
TEST(TestURIUtilsDiscPaths, GetDiscTitlesPaths)
{
  using Paths = std::vector<std::string>;
  EXPECT_EQ(Paths{"dvd://%2fsomepath%2fpath%2f/title/"},
            URIUtils::GetDiscTitlesPaths("/somepath/path/VIDEO_TS/VIDEO_TS.IFO"));
  EXPECT_EQ(Paths{"bluray://%2fsomepath%2fpath%2f/BDMV/PLAYLIST/"},
            URIUtils::GetDiscTitlesPaths("/somepath/path/BDMV/index.bdmv"));

  const std::string image{"/somepath/path/movie.iso"};
  EXPECT_EQ((Paths{URIUtils::GetBlurayPlaylistPath(image),
                   URIUtils::GetDiscPath(image, ImageDisc::DVD) + "title/"}),
            URIUtils::GetDiscTitlesPaths(image));

  EXPECT_EQ(Paths{}, URIUtils::GetDiscTitlesPaths("/somepath/path/VIDEO_TS.IFO"));
  EXPECT_EQ(Paths{}, URIUtils::GetDiscTitlesPaths("/somepath/path/movie.mkv"));
}

TEST(TestURIUtilsDiscPaths, GetDiscTitleFromPathOfADvd)
{
  EXPECT_EQ(1, URIUtils::GetDiscTitleFromPath("dvd://%2fsomepath%2fpath%2f/title/01"));
  EXPECT_EQ(12, URIUtils::GetDiscTitleFromPath(
                    "dvd://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/title/12"));

  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("dvd://%2fsomepath%2fpath%2f/title/"));
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("dvd://%2fsomepath%2fpath%2f/title/00"));
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("dvd://%2fsomepath%2fpath%2f/menu"));
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("dvd://%2fsomepath%2fpath%2f/root/titles"));
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("dvd://%2fsomepath%2fpath%2f/root/episode/3/04"));
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("/somepath/path/VIDEO_TS/VIDEO_TS.IFO"));
  // A title of the disc in the drive isn't named by a disc url
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("dvd://1/title/01"));
}

TEST(TestURIUtilsDiscPaths, TheBaseOfADvd)
{
  EXPECT_EQ("/somepath/path/", URIUtils::GetDiscBase("/somepath/path/VIDEO_TS/VIDEO_TS.IFO"));
  EXPECT_EQ("/somepath/path/", URIUtils::GetDiscBase("dvd://%2fsomepath%2fpath%2f/title/01"));
  EXPECT_EQ("/somepath/path/", URIUtils::GetDiscBasePath("dvd://%2fsomepath%2fpath%2f/title/01"));

  const std::string image{"dvd://udf%3a%2f%2f%252fsomepath%252fpath%252fmovie.iso%2f/title/01"};
  EXPECT_EQ("/somepath/path/movie.iso", URIUtils::GetDiscBase(image));
  EXPECT_EQ("/somepath/path/", URIUtils::GetDiscBasePath(image));
}

TEST(TestURIUtilsDiscPaths, GetDiscTitlesPath)
{
  for (const auto& [file, playlist, titles, options, expected] : GetDiscTitlesPathCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscTitlesPath(file, titles, options)) << file;
    EXPECT_EQ(expected, URIUtils::GetDiscTitlesPath(playlist, titles, options)) << playlist;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscEpisodePath)
{
  for (const auto& [file, playlist, expected] : GetDiscEpisodePathCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscEpisodePath(file, 3, 4)) << file;
    EXPECT_EQ(expected, URIUtils::GetDiscEpisodePath(playlist, 3, 4)) << playlist;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscExtraTitlesPath)
{
  for (const auto& [file, playlist, expected] : GetDiscExtraTitlesPathCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscExtraTitlesPath(file)) << file;
    EXPECT_EQ(expected, URIUtils::GetDiscExtraTitlesPath(playlist)) << playlist;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscExtrasPath)
{
  for (const auto& [file, playlist, expected] : GetDiscExtrasPathCases)
  {
    EXPECT_EQ(expected, URIUtils::GetDiscExtrasPath(file)) << file;
    if (playlist)
    {
      EXPECT_EQ(expected, URIUtils::GetDiscExtrasPath(playlist)) << playlist;
    }
  }
}

TEST(TestURIUtilsDiscPaths, GetBlurayPlaylistPath)
{
  for (const auto& [file, playlistFolder, playlist] : GetBlurayPlaylistPathCases)
  {
    EXPECT_EQ(playlistFolder, URIUtils::GetBlurayPlaylistPath(file)) << file;
    EXPECT_EQ(playlist, URIUtils::GetBlurayPlaylistPath(file, 800)) << file;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscTitlePath)
{
  for (const auto& [file, titleFolder, title] : GetBlurayPlaylistPathCases)
  {
    EXPECT_EQ(titleFolder, URIUtils::GetDiscTitlePath(file)) << file;
    EXPECT_EQ(title, URIUtils::GetDiscTitlePath(file, 800)) << file;
    EXPECT_EQ(title, URIUtils::GetDiscTitlePath(title, 800)) << title;
  }
}

TEST(TestURIUtilsDiscPaths, GetDiscTitleFromPath)
{
  for (const auto& [file, title, expected] : GetDiscBaseCases)
  {
    EXPECT_EQ(800, URIUtils::GetDiscTitleFromPath(title)) << title;
    EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath(file)) << file;
  }
  EXPECT_EQ(-1, URIUtils::GetDiscTitleFromPath("bluray://%2fsomepath%2fpath%2f/menu"));
}

TEST(TestURIUtilsDiscPaths, GetBlurayPlaylistFromPath)
{
  for (const auto& [file, playlist, expected] : GetDiscBaseCases)
  {
    EXPECT_EQ(800, URIUtils::GetBlurayPlaylistFromPath(playlist)) << playlist;
  }
}

// Kodi loads the language after the settings, as here. The word may hold characters that are special
// in an expression.
TEST(TestURIUtilsDiscPaths, APartNumberIsNamedInTheGuiLanguageOrInEnglish)
{
  const std::string folder{"special://temp/TestURIUtilsDiscPaths/"};
  ASSERT_TRUE(XFILE::CDirectory::Create(folder));
  const std::string po{"msgid \"\"\nmsgstr \"\"\n\n"
                       "msgctxt \"#427\"\nmsgid \"Disc\"\nmsgstr \"Диск (DVD)\"\n"};
  XFILE::CFile file;
  ASSERT_TRUE(file.OpenForWrite(folder + "strings.po", true));
  ASSERT_EQ(static_cast<ssize_t>(po.size()), file.Write(po.data(), po.size()));
  file.Close();
  CLocalizeStrings& strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  ASSERT_TRUE(strings.Load(folder, ""));
  const std::string titleRegex{URIUtils::GetTitleTrailingPartNumberRegex()};
  const std::string pathRegex{URIUtils::GetTrailingPartNumberRegex()};
  // Below a folder whose name isn't UTF-8
  const std::string number{
      CUtil::GetPartNumberFromPath("/movies/\xE9t\xE9/Movie/Disc 2/Movie.mkv")};
  strings.Clear();

  CRegExp title{true, CRegExp::autoUtf8, titleRegex.c_str()};
  EXPECT_EQ(5, title.RegFind("Movie (Диск (DVD) 2)"));
  EXPECT_EQ(5, title.RegFind("Movie (Disc 2)"));
  CRegExp path{true, CRegExp::autoUtf8, pathRegex.c_str()};
  EXPECT_EQ(13, path.RegFind("/movies/Movie/диск (dvd) 2"));
  EXPECT_EQ("2", path.GetMatch(1));
  EXPECT_EQ(13, path.RegFind("/movies/Movie/Disc 2"));
  // An Arabic digit, which the number's users can't convert
  EXPECT_EQ(-1, path.RegFind("/movies/Movie/Disc ٢"));
  EXPECT_EQ("2", number);
}

TEST(TestURIUtilsDiscPaths, RemovePartNumberFromTitle)
{
  const std::string r{URIUtils::GetTitleTrailingPartNumberRegex()};
  CRegExp regex{true, CRegExp::autoUtf8, r.c_str()};

  for (const auto& [title, position] : PartNumberCases)
  {
    EXPECT_EQ(position, regex.RegFind(title)) << title;
  }
}
