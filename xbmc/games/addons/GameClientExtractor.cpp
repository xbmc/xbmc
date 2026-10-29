/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GameClientExtractor.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "games/GameUtils.h"
#include "utils/Crc32.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#if defined(TARGET_WINDOWS)
#include "platform/win32/CharsetConverter.h"
#endif

#include <algorithm>
#include <cstdint>
#include <vector>

using namespace KODI;
using namespace GAME;

namespace
{
constexpr size_t MAX_NAME_BYTES = 40;

/*!
 * \brief A checksum that tells an archive from another of the same name
 *
 * Covers the size and both ends of the file, not all of it, as it is taken at
 * every start and the archive may be a CD image on a network share. A .zip or
 * .7z ends with the checksums of the files in it, and the last megabyte holds
 * those of thousands.
 *
 * \return The checksum in hex, or empty if the archive can't be read
 */
std::string ArchiveChecksum(const std::string& archive)
{
  constexpr int64_t START_SIZE = 64 * 1024;
  constexpr int64_t END_SIZE = 1024 * 1024;

  XFILE::CFile file;
  if (!file.Open(archive))
    return "";

  const int64_t size = file.GetLength();
  const std::string sizeText = std::to_string(size);
  Crc32 crc;
  crc.Compute(sizeText.c_str(), sizeText.size());

  std::vector<char> buffer(END_SIZE);
  const auto addPart = [&](int64_t start, int64_t left)
  {
    if (file.Seek(start) != start)
      return false;
    while (left > 0)
    {
      const ssize_t read = file.Read(buffer.data(), static_cast<size_t>(left));
      if (read <= 0)
        return false;
      crc.Compute(buffer.data(), static_cast<size_t>(read));
      left -= read;
    }
    return true;
  };

  if (!addPart(0, std::min(START_SIZE, size)))
    return "";
  if (size > START_SIZE)
  {
    const int64_t start = std::max(START_SIZE, size - END_SIZE);
    if (!addPart(start, size - start))
      return "";
  }

  return StringUtils::Format("{:08x}", static_cast<uint32_t>(crc));
}

/*!
 * \brief The folder an archive's games are copied to, for a client that reads
 * only local files
 *
 * It sits beside the folders that hold each game's saves and is named after
 * the archive the same way, with a folder in it for each archive that has had
 * that name. The name has to stay the same between versions: copies are kept
 * and never overwritten, because a disk-based game saves onto its own disks.
 *
 * The archive's name is cut short, as an emulator on Windows can't open a path
 * of 260 characters, and the copy's name often repeats it.
 *
 * \return The folder, or empty if the archive can't be read
 */
std::string ExtractedFolder(const std::string& archivedPath)
{
  const std::string archive = CURL(archivedPath).GetHostName();
  const std::string checksum = ArchiveChecksum(archive);
  if (checksum.empty())
    return "";

  std::string folder = CGameUtils::GetGameFolder(archive);
  const size_t name = folder.rfind('/') + 1;
  const size_t crc = folder.rfind('_');
  if (crc - name > MAX_NAME_BYTES)
  {
    // Without splitting a UTF-8 character
    size_t end = name + MAX_NAME_BYTES;
    while (end > name && (static_cast<unsigned char>(folder[end]) & 0xC0) == 0x80)
      --end;
    folder.erase(end, crc - end);
  }

  return folder + "_extracted/" + checksum + "/";
}

//! Whether a name read from an archive stays inside the folder it is copied to
bool IsSafeName(const std::string& name)
{
  return !name.empty() && name != "." && name != ".." &&
         name.find_first_of("/\\") == std::string::npos;
}

//! Whether a game can span several of these, so that the player swaps them.
//! An emulator refuses a playlist of cartridges.
bool IsSwappable(const std::string& path)
{
  return URIUtils::HasExtension(path, ".2hd|.88d|.98d|.adf|.adz|.atr|.atx|.cas|.ccd|.cdi|.cdt|"
                                      ".chd|.cue|.d64|.d71|.d80|.d81|.d82|.d88|.d98|.dcm|.dim|"
                                      ".dms|.do|.dsk|.dup|.fdd|.fdi|.g64|.gdi|.hdm|.ima|.img|"
                                      ".ipf|.iso|.mds|.msa|.nib|.nrg|.pbp|.po|.scl|.st|.stx|.t64|"
                                      ".tap|.tfd|.toc|.trd|.tzx|.u88|.udf|.woz|.xdf|.xfd");
}

//! Whether a file names others that are played with it, as a cue sheet names its tracks
bool NamesOtherFiles(const std::string& path)
{
  return URIUtils::HasExtension(path, ".cue|.ccd|.gdi|.m3u|.mds|.toc");
}

//! The name a file is written under until it is complete. It is outside the
//! archive's folder, so no file in the archive can share it, and the same for
//! every archive of that name, so the next start replaces one that an
//! interrupted copy left behind.
std::string PartialName(const std::string& extractedFolder)
{
  return URIUtils::AddFileToFolder(URIUtils::GetParentPath(extractedFolder), "copy.partial");
}

// Copied under a temporary name and then renamed, so a copy that was
// interrupted is never taken for a complete one on a later start
bool CopyWhole(const std::string& from, const std::string& to, const std::string& partial)
{
  if (XFILE::CFile::Copy(from, partial) && XFILE::CFile::Rename(partial, to))
    return true;

  XFILE::CFile::Delete(partial);
  return false;
}
} // namespace

CGameClientExtractor::CGameClientExtractor(bool supportsFolders, bool supportsPlaylists)
  : m_supportsFolders(supportsFolders),
    m_supportsPlaylists(supportsPlaylists)
{
}

std::string CGameClientExtractor::Extract(const std::string& archivedPath) const
{
  // Forget the listings of an archive that may have been replaced since. The
  // archive is listed again before anything is copied, which reads a changed
  // one afresh.
  CURL root(archivedPath);
  root.SetFileName("");
  g_directoryCache.ClearSubPaths(root);

  std::string game = m_supportsFolders ? ExtractArchive(archivedPath) : ExtractGame(archivedPath);

#if defined(TARGET_WINDOWS)
  if (KODI::PLATFORM::WINDOWS::ToW(game).size() >= MAX_PATH)
  {
    CLog::Log(LOGERROR, "GameClientExtractor: The path is too long for an emulator: {}",
              CURL::GetRedacted(game));
    return "";
  }
#endif

  return game;
}

std::string CGameClientExtractor::ExtractGame(const std::string& archivedPath) const
{
  std::string folder = ExtractedFolder(archivedPath);
  if (folder.empty())
    return "";

  const std::string partial = PartialName(folder);

  if (!XFILE::CDirectory::Exists(folder) && !XFILE::CDirectory::Create(folder))
    return "";

  // Folders in an archive can hold files of the same name, so the copy keeps
  // the folder the game is in
  const std::string inside = URIUtils::GetDirectory(CURL(archivedPath).GetFileName());
  for (const std::string& part : StringUtils::Split(inside, '/'))
  {
    if (part.empty())
      continue;
    if (!IsSafeName(part))
      return "";
    folder = URIUtils::AddFileToFolder(folder, part) + "/";
    if (!XFILE::CDirectory::Exists(folder) && !XFILE::CDirectory::Create(folder))
      return "";
  }

  // The files a sheet or playlist names come with it, in the folders they are in
  if (NamesOtherFiles(archivedPath) &&
      !CopyTree(URIUtils::GetDirectory(archivedPath), folder, partial))
  {
    CLog::Log(LOGERROR, "GameClientExtractor: Failed to extract {}",
              CURL::GetRedacted(archivedPath));
    return "";
  }

  std::vector<std::string> disks{archivedPath};
  const std::string extension = URIUtils::GetExtension(archivedPath);
  CFileItemList siblings;
  // Listed as plain files, as a disc image would otherwise be a folder. A
  // cartridge needs it too, as this is what reads a replaced archive afresh.
  if (XFILE::CDirectory::GetDirectory(URIUtils::GetDirectory(archivedPath), siblings, extension,
                                      XFILE::DIR_FLAG_NO_FILE_DIRS) &&
      IsSwappable(archivedPath))
  {
    for (const auto& sibling : siblings)
    {
      // Listed paths need not be spelled as the one asked for, so compare names
      if (!sibling->IsFolder() &&
          URIUtils::GetFileName(sibling->GetPath()) != URIUtils::GetFileName(archivedPath))
        disks.push_back(sibling->GetPath());
    }
  }
  std::sort(disks.begin() + 1, disks.end());

  std::vector<std::string> names;
  for (const std::string& disk : disks)
  {
    const std::string name = URIUtils::GetFileName(disk);
    if (!IsSafeName(name))
      return "";
    const std::string target = URIUtils::AddFileToFolder(folder, name);

    if (!XFILE::CFile::Exists(target) && !CopyWhole(disk, target, partial))
    {
      CLog::Log(LOGERROR, "GameClientExtractor: Failed to extract {}", CURL::GetRedacted(disk));
      return "";
    }
    names.push_back(name);
  }

  std::string game = URIUtils::AddFileToFolder(folder, names.front());

  // A playlist lets the emulator swap to the other disks
  if (names.size() > 1 && m_supportsPlaylists)
  {
    // Named so it can't replace a playlist that came out of the archive
    std::string playlist = game;
    URIUtils::RemoveExtension(playlist);
    playlist += ".kodi.m3u";

    // A playlist is replaced only through a complete copy written aside, so a
    // failed write never leaves a partial one. Rename can't replace a file on
    // every platform, so an outdated playlist is removed first.
    std::string content;
    for (const std::string& name : names)
    {
      // A line that starts with # is a comment
      if (name.starts_with('#'))
        content += "./";
      content += name + "\n";
    }
    std::vector<uint8_t> current;
    if (XFILE::CFile().LoadFile(playlist, current) < 0 ||
        std::string(current.begin(), current.end()) != content)
    {
      XFILE::CFile file;
      const bool written =
          file.OpenForWrite(partial, true) &&
          file.Write(content.data(), content.size()) == static_cast<ssize_t>(content.size());
      file.Close();
      if (!written || (XFILE::CFile::Exists(playlist) && !XFILE::CFile::Delete(playlist)) ||
          !XFILE::CFile::Rename(partial, playlist))
        XFILE::CFile::Delete(partial);
    }

    if (XFILE::CFile::Exists(playlist))
      game = playlist;
  }

  CLog::Log(LOGDEBUG, "GameClientExtractor: Playing {} from its extracted copy",
            CURL::GetRedacted(game));

  return CSpecialProtocol::TranslatePath(game);
}

std::string CGameClientExtractor::ExtractArchive(const std::string& archivedPath)
{
  CURL root(archivedPath);
  const std::string inside = root.GetFileName();
  root.SetFileName("");

  if (!std::ranges::all_of(StringUtils::Split(inside, '/'), IsSafeName))
    return "";

  const std::string folder = ExtractedFolder(archivedPath);
  if (folder.empty())
    return "";

  // Every start fills in what an unpacking cut short left out
  if ((!XFILE::CDirectory::Exists(folder) && !XFILE::CDirectory::Create(folder)) ||
      !CopyTree(root.Get(), folder, PartialName(folder)))
  {
    CLog::Log(LOGERROR, "GameClientExtractor: Failed to extract {}", CURL::GetRedacted(root.Get()));
    return "";
  }

  const std::string game = URIUtils::AddFileToFolder(folder, inside);
  CLog::Log(LOGDEBUG, "GameClientExtractor: Playing {} from its extracted folder",
            CURL::GetRedacted(game));

  return CSpecialProtocol::TranslatePath(game);
}

bool CGameClientExtractor::CopyTree(const std::string& from,
                                    const std::string& to,
                                    const std::string& partial)
{
  CFileItemList items;
  if (!XFILE::CDirectory::GetDirectory(from, items, "", XFILE::DIR_FLAG_NO_FILE_DIRS))
    return false;

  for (const auto& item : items)
  {
    if (!IsSafeName(item->GetLabel()))
    {
      CLog::Log(LOGERROR, "GameClientExtractor: Refusing archive entry {}",
                CURL::GetRedacted(item->GetPath()));
      return false;
    }
    const std::string target = URIUtils::AddFileToFolder(to, item->GetLabel());
    if (item->IsFolder())
    {
      if ((!XFILE::CDirectory::Exists(target) && !XFILE::CDirectory::Create(target)) ||
          !CopyTree(item->GetPath(), URIUtils::AddFileToFolder(target, ""), partial))
        return false;
    }
    else if (!XFILE::CFile::Exists(target) && !CopyWhole(item->GetPath(), target, partial))
      return false;
  }

  return true;
}
