/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "MediaSource.h" // Definition of std::vector<CMediaSource>
#include "language/LanguageTag.h"
#include "media/MediaSection.h"
#include "utils/Digest.h"
#include "utils/RegExp.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

//! \brief Enumeration of filesystem types for LegalPath/FileName
enum class LegalPath
{
  NONE,
  WIN32_COMPAT,
#ifdef TARGET_WINDOWS
  DEFAULT = WIN32_COMPAT,
#else
  DEFAULT = NONE,
#endif
};

class CFileItem;
class CFileItemList;
class CVideoInfoTag;
class CURL;

struct ExternalStreamInfo
{
  std::string name;
  KODI::LANGUAGE::CLanguageTag language;
  unsigned int flag = 0;
};

/*!
 \brief Folder listings, each made once by the first caller and shared by later ones, from any
 thread. What is saved in a folder after its first listing isn't seen until that is forgotten: a
 subtitle saved while a library scan runs is missing from the videos looked up after it, until they
 are refreshed.
 */
class CFolderListings
{
public:
  CFolderListings();
  ~CFolderListings();
  CFolderListings(const CFolderListings&) = delete;
  CFolderListings& operator=(const CFolderListings&) = delete;

  /*!
   \brief Append a folder's listing to \p items, made by \p list for the first to ask for it only
   \param listings where the listing is kept, or nullptr to list the folder afresh
   \param what what the folder is listed for, as one folder's listings for different things differ
   \param list lists the folder, and returns false if it couldn't. Those that waited for it take
   that; the next to ask lists the folder again.
   */
  static void Get(CFolderListings* listings,
                  const std::string& folder,
                  std::string_view what,
                  CFileItemList& items,
                  const std::function<bool(CFileItemList&)>& list);

  //! \brief Drop the listings of \p folder and of the folders below it
  void Forget(const std::string& folder);

private:
  struct Listings;
  std::unique_ptr<Listings> m_listings;
};

class CUtil
{
  CUtil() = delete;

public:
  static void CleanString(const std::string& strFileName,
                          std::string& strTitle,
                          std::string& strTitleAndYear,
                          std::string& strYear,
                          bool bRemoveExtension = false,
                          bool bCleanChars = true);

  static std::string GetTitleFromPath(const CURL& url, bool bIsFolder = false);
  static std::string GetTitleFromPath(const std::string& strFileNameAndPath, bool bIsFolder = false);

  /*! \brief Return the part number in case the last segment of given path ends with
   'Disc', 'Disk' and the locale specific spelling, as well as 'CD', and 'DVD'
   \return the part number as string if found, empty string otherwise.
   */
  static std::string GetPartNumberFromPath(std::string path);

  enum class PreserveFileName : bool
  {
    REMOVE,
    KEEP
  };

  /*! \brief Remove last segment of the given path if it matches with
   'Disc', 'Disk' and the locale specific spelling, as well as 'CD', and 'DVD' along with any disc folders
   (ie. BDMV or VIDEO_TS).
   \return the given path with last segment removed if it matches, unchanged path otherwise.
   */
  static std::string RemoveTrailingPartNumberSegmentFromPath(std::string path,
                                                             PreserveFileName preserveFileName);

  static void GetQualifiedFilename(const std::string &strBasePath, std::string &strFilename);
  static void RunShortcut(const char* szPath);
  static std::string GetHomePath(
      const std::string& strTarget = "KODI_HOME"); // default target is "KODI_HOME"
  static bool ExcludeFileOrFolder(const std::string& strFileOrFolder,
                                  const std::vector<std::string>& regexps,
                                  KODI::REGEXP::RegExpCache* cache);
  static void GetFileAndProtocol(const std::string& strURL, std::string& strDir);
  static int GetDVDIfoTitle(const std::string& strPathFile);

  static bool IsPicture(const std::string& strFile);
  /// Get resolved filesystem location of splash image
  static std::string GetSplashPath();

  /*! \brief retrieve MD5sum of a file
   \param strPath - path to the file to MD5sum
   \return md5 sum of the file
   */
  static std::string GetFileDigest(const std::string& strPath, KODI::UTILITY::CDigest::Type type);
  static bool GetDirectoryName(const std::string& strFileName, std::string& strDescription);
  static void GetDVDDriveIcon(const std::string& strPath, std::string& strIcon);
  static void RemoveTempFiles();

  static void ClearSubtitles();
  /** \brief Retrieves paths of external subtitle files for a given video.
  *   \param[in] strMovie The full path of the video file.
  *   \param[out] vecSubtitles The full paths of the subtitle files found.
  *   \param[in] tag The video's info, if any, so an episode's own subtitles are found
  *   \param[in] listingFlags added to the flags the video's folder is listed with, eg.
  *   DIR_FLAG_READ_CACHE by a scan that has just listed it. The folders of subtitles in it, archives
  *   and the custom folder are listed as without them.
  *   \param[in] listings shared listings of the folders, or nullptr to list them afresh
  */
  static void ScanForExternalSubtitles(const std::string& strMovie,
                                       std::vector<std::string>& vecSubtitles,
                                       const CVideoInfoTag* tag = nullptr,
                                       int listingFlags = 0,
                                       CFolderListings* listings = nullptr);

  /** \brief Retrieves stream info of external associated files, e.g., subtitles, for a given video.
  *   \param[in] videoPath The full path of the video file.
  *   \param[in] associatedFile A file that provides additional streams for the given video file.
  *   \param[in] tag The video's info, if any, so an episode's own name is left out of the stream's
  *   \return stream info for the given associatedFile
  */
  static ExternalStreamInfo GetExternalStreamDetailsFromFilename(
      const std::string& videoPath,
      const std::string& associatedFile,
      const CVideoInfoTag* tag = nullptr);
  static bool FindVobSubPair( const std::vector<std::string>& vecSubtitles, const std::string& strIdxPath, std::string& strSubPath );
  static bool IsVobSub(const std::vector<std::string>& vecSubtitles, const std::string& strSubPath);
  static std::string GetVobSubSubFromIdx(const std::string& vobSubIdx);
  static std::string GetVobSubIdxFromSub(const std::string& vobSub);

  /** \brief Retrieves paths of external audio files for a given video.
  *   \param[in] videoPath The full path of the video file.
  *   \param[in,out] vecAudio The full paths of all found external audio files are appended to
  *               it. What it already holds, such as the video itself, is kept.
  *   \param[in] tag The video's info, if any, so an episode's own audio is found
  */
  static void ScanForExternalAudio(const std::string& videoPath,
                                   std::vector<std::string>& vecAudio,
                                   const CVideoInfoTag* tag = nullptr);
  static int64_t ToInt64(uint32_t high, uint32_t low);
  static std::string GetNextFilename(const std::string &fn_template, int max);
  static std::string GetNextPathname(const std::string &path_template, int max);
  static void StatToStatI64(struct _stati64 *result, struct stat *stat);
  static void StatToStat64(struct __stat64 *result, const struct stat *stat);
  static void Stat64ToStatI64(struct _stati64 *result, struct __stat64 *stat);
  static void StatI64ToStat64(struct __stat64 *result, struct _stati64 *stat);
  static void Stat64ToStat(struct stat *result, struct __stat64 *stat);
#ifdef TARGET_WINDOWS
  static void Stat64ToStat64i32(struct _stat64i32 *result, struct __stat64 *stat);
#endif
  static bool CreateDirectoryEx(const std::string& strPath);

  static std::string MakeLegalFileName(std::string strFile,
                                       LegalPath LegalType = LegalPath::DEFAULT);
  static std::string MakeLegalPath(const std::string& strPath,
                                   LegalPath LegalType = LegalPath::DEFAULT);
  static std::string ValidatePath(
      std::string path,
      bool bFixDoubleSlashes =
          false); ///< return a validated path, with correct directory separators.

  /*! \brief Split a comma separated parameter list into separate parameters.
   Takes care of the case where we may have a quoted string containing commas, or we may
   have a function (i.e. parentheses) with multiple parameters as a single parameter.

   eg:

    foo, bar(param1, param2), foo

   will return:

    "foo", "bar(param1, param2)", and "foo".

   \param paramString the string to break up
   \param parameters the returned parameters
   */
  static void SplitParams(const std::string& paramString, std::vector<std::string>& parameters);
  static int GetMatchingSource(const std::string& strPath,
                               std::vector<CMediaSource>& sources,
                               bool& bIsSourceName);
  static std::string TranslateSpecialSource(const std::string &strSpecial);
  static void DeleteDirectoryCache(const std::string &prefix = "");
  static void DeleteMusicDatabaseDirectoryCache();
  static void DeleteVideoDatabaseDirectoryCache();
  static std::string MusicPlaylistsLocation();
  static std::string VideoPlaylistsLocation();

  //! \brief The folders under the playlists path that hold music, video and mixed playlists.
  static constexpr char MUSIC_PLAYLISTS_FOLDER[] = "music";
  static constexpr char VIDEO_PLAYLISTS_FOLDER[] = "video";
  static constexpr char MIXED_PLAYLISTS_FOLDER[] = "mixed";

  //! \brief The path listing the playlists of \p section: special://musicplaylists/ or
  //! special://videoplaylists/. Empty for a section without playlists of its own.
  static std::string PlaylistsPathOf(KODI::MEDIA::MediaSection section);

  //! \brief Whether \p path lists the playlists of \p section, as its special:// path or the
  //! location that path resolves to.
  static bool IsPlaylistsPath(const std::string& path, KODI::MEDIA::MediaSection section);

  //! \brief Whether \p path lies in the playlists folder of \p section, under its special:// path or
  //! the folders that path resolves to, wherever the user keeps playlists.
  static bool IsInPlaylistsFolder(const std::string& path, KODI::MEDIA::MediaSection section);

  static void GetSkinThemes(std::vector<std::string>& vecTheme);
  static void GetRecursiveListing(const std::string& strPath,
                                  CFileItemList& items,
                                  const std::string& strMask,
                                  unsigned int flags = 0 /* DIR_FLAG_DEFAULTS */);
  static void ForceForwardSlashes(std::string& strPath);

  static double AlbumRelevance(const std::string& strAlbumTemp1, const std::string& strAlbum1, const std::string& strArtistTemp1, const std::string& strArtist1);
  static bool MakeShortenPath(std::string StrInput, std::string& StrOutput, size_t iTextMaxLength);
  /*! \brief Checks whether the supplied path supports Write file operations (e.g. Rename, Delete, ...)

   \param strPath the path to be checked

   \return true if Write file operations are supported, false otherwise
   */
  static bool SupportsWriteFileOperations(const std::string& strPath);
  /*! \brief Checks whether a file or folder can be offered for deleting or renaming

   What is in an archive or a disc image can't be, while SupportsWriteFileOperations() goes by where
   the archive or image is.

   \param path the path to be checked, blank for an item without a file, such as a tag

   \return true if it can be deleted and renamed, false otherwise
   */
  static bool SupportsDeleteAndRename(const std::string& path);
  /*! \brief Checks whether the supplied path supports Read file operations (e.g. Copy, ...)

   \param strPath the path to be checked

   \return true if Read file operations are supported, false otherwise
   */
  static bool SupportsReadFileOperations(const std::string& strPath);
  static std::string GetDefaultFolderThumb(const std::string &folderThumb);

  static void InitRandomSeed();

  // Get decimal integer representation of roman digit, ivxlcdm are valid
  // return 0 for other chars;
  static int LookupRomanDigit(char roman_digit);
  // Translate a string of roman numerals to decimal a decimal integer
  // return -1 on error, valid range is 1-3999
  static int TranslateRomanNumeral(const char* roman_numeral);

#if defined(TARGET_POSIX) && !defined(TARGET_DARWIN_TVOS)
  //
  // Forks to execute a shell command.
  //
  static bool Command(const std::vector<std::string>& arrArgs, bool waitExit = false);

  //
  // Forks to execute an unparsed shell command line.
  //
  static bool RunCommandLine(const std::string& cmdLine, bool waitExit = false);
#endif
  static std::string ResolveExecutablePath();
  static std::string GetFrameworksPath(bool forPython = false);

  static bool CanBindPrivileged();
  static bool ValidatePort(int port);

  /*!
   * \brief Thread-safe random number generation
   */
  static int GetRandomNumber();

  static int64_t ConvertSecsToMilliSecs(double secs) { return static_cast<int64_t>(secs * 1000); }
  static double ConvertMilliSecsToSecs(int64_t offset) { return offset / 1000.0; }
  static int64_t ConvertMilliSecsToSecsInt(int64_t offset) { return offset / 1000; }
  static int64_t ConvertMilliSecsToSecsIntRounded(int64_t offset) { return ConvertMilliSecsToSecsInt(offset + 499); }

  /** \brief Copy files from the application bundle over to the user data directory in Application Support/Kodi.
  */
  static void CopyUserDataIfNeeded(const std::string& strPath,
                                   const std::string& file,
                                   const std::string& destname = "");

  /*!
   *\brief Converts byte array in big endian format to hex string
   *\param buf byte array
   *\param count number of bytes to format (string padded with 0s)
   *\return hex string
   */
  static std::string GetHexString(const std::span<const uint8_t>& buf, int count);

  /*! \brief Retrieves the base path and the filename of a given video.
   *  \param[in]  videoPath The full path of the video file.
   *  \param[out] basePath The base path of the given video.
   *  \param[out] videoFileName The file name of the given video.
   *  \note Non-file identifiers clear both outputs. URI paths whose query identifies
   *        the resource retain the raw query and fragment in basePath.
   */
  static void GetVideoBasePathAndFileName(const std::string& videoPath,
                                          std::string& basePath,
                                          std::string& videoFileName);

  /*! \brief The names a version (playlist) of a bluray, or an episode, gives its own files beside
   *         its disc or file, as it does its art: index-S01E01, S01E01, index-00800 and 00800 for
   *         a folder rip (VIDEO_TS-S01E01 for a dvd), M3GAN-00800 for M3GAN.iso, Show-S01E01 for
   *         Show.iso or Show.mkv. An episode's come first.
   *  \param[in] videoPath The path of the video, a bluray:// playlist path for a version.
   *  \param[in] tag The video's info, if any, for an episode's season and episode.
   *  \return The names, without an extension, or none if the video is neither.
   */
  static std::vector<std::string> GetVersionFileNames(const std::string& videoPath,
                                                      const CVideoInfoTag* tag = nullptr);

  /*! \brief Whether a file found for a version (playlist) of a bluray, or for an episode, is
   *         another version's or episode's, named as GetVersionFileNames() names it (M3GAN-00801,
   *         index-00801, 00801, index-S01E02, S01E02), or in an archive so named.
   *  \param[in] file The file found.
   *  \param[in] videoName The name the video's files are found by, from
   *             GetVideoBasePathAndFileName().
   *  \param[in] videoPath The path of the video.
   *  \param[in] tag The video's info, if any, for an episode's season and episode.
   */
  static bool IsAnotherVersionsFile(const std::string& file,
                                    const std::string& videoName,
                                    const std::string& videoPath,
                                    const CVideoInfoTag* tag = nullptr);

  /*! \brief Whether a video is an extra the library stores as one of a disc's playlists, such as a
   *         featurette on the movie's own disc. The files beside a disc it shares, named after the
   *         disc, are another video's, so only those named for its playlist are its own. An extra
   *         that is a whole disc of its own plays one of its playlists too, but keeps the disc's.
   *  \param[in] videoPath The path the video plays, a bluray:// playlist path for a disc's.
   *  \param[in] tag The video's info, if any, whose file id is the library's for the extra.
   */
  static bool IsDiscPlaylistExtra(const std::string& videoPath, const CVideoInfoTag* tag);

  /*! \brief If a file has a stack://, bluray:// or archive (zip://, rar://, archive://) path,
   *         use the dynamic path for updates (settings, SaveFileStateJob) instead of the real path.
   *  \param item The file item to check.
   *  \return true if dynamic path should be used, false otherwise.
   */
  static bool UseDynPathForAddOrUpdate(const CFileItem& item);

#if !defined(TARGET_WINDOWS)
private:
  static unsigned int s_randomSeed;
#endif

protected:
  /** \brief Retrieves FileItems that could contain associated files of a given video.
    *   \param[in]  videoPath The full path of the video file.
    *   \param[in]  item_exts A | separated string of extensions specifying the associated files.
    *   \param[in]  sub_dirs A vector of sub directory names to look for.
    *   \param[out] items A List of FileItems to scan for associated files.
    *   \return Whether every folder could be listed.
    */
  static bool GetItemsToScan(const std::string& videoPath,
                             const std::string& item_exts,
                             const std::vector<std::string>& sub_dirs,
                             CFileItemList& items,
                             int listingFlags = 0);

  /** \brief Searches for associated files of a given video.
    *   \param[in]  videoName The name of the video file.
    *   \param[in]  items A List of FileItems to scan for associated files.
    *   \param[in]  item_exts A vector of extensions specifying the associated files.
    *   \param[out] associatedFiles A vector containing the full paths of all found associated files.
    */
  static void ScanPathsForAssociatedItems(const std::string& videoName,
                                          CFileItemList& items,
                                          const std::vector<std::string>& item_exts,
                                          std::vector<std::string>& associatedFiles);

  /** \brief Determines if the given path is an archive and scans it for associated files of a given video.
    *   \param path The path of the file.
    *   \param videoName The name of the video file.
    *   \param item_exts A vector of extensions specifying the associated files.
    *   \param associatedFiles A vector containing the full paths of all found associated files.
    *   \param[in]  depth The current recursion depth. Callers do not need to set this.
    *   \return An integer indicating the number of associated files found or -1 if not an archive.
    */
  static int DetermineArchiveAndScanForAssociatedItems(const std::string& path,
                                                       const std::string& videoName,
                                                       const std::vector<std::string>& item_exts,
                                                       std::vector<std::string>& associatedFiles,
                                                       int depth = 0);

  /** \brief Searches in an archive for associated files of a given video.
    *   \param[in]  strArchivePath The full path of the archive.
    *   \param[in]  videoNameNoExt The filename of the video without extension for which associated files should be retrieved.
    *   \param[in]  item_exts A vector of extensions specifying the associated files.
    *   \param[in]  depth The current recursion depth.
    *   \param[out] associatedFiles A vector containing the full paths of all found associated files.
    */
  static int ScanArchiveForAssociatedItems(const std::string& strArchivePath,
                                           const std::string& videoNameNoExt,
                                           const std::vector<std::string>& item_exts,
                                           std::vector<std::string>& associatedFiles,
                                           int depth);
};
