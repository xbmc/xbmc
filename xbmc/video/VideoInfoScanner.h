/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "InfoScanner.h"
#include "VideoDatabase.h"
#include "VideoManagerTypes.h"
#include "addons/Scraper.h"
#include "settings/VideoVersionsSettings.h"
#include "utils/RegExp.h"
#include "utils/StreamDetails.h"
#include "video/VideoInfoScannerArt.h"
#include "video/VideoInfoScannerExtras.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

class CAdvancedSettings;
class CRegExp;
class CFileItem;
class CFileItemList;

namespace KODI::VIDEO
{
class CFilenameAttributes;
class IVideoInfoTagLoader;
class ISetInfoTagLoader;

typedef struct SScanSettings
{
  SScanSettings()
  {
    parent_name = false;
    parent_name_root = false;
    noupdate = false;
    exclude = false;
    m_allExtAudio = false;
    recurse = 1;
  }
  bool parent_name; /* use the parent dirname as name of lookup */
  bool
      parent_name_root; /* use the name of directory where scan started as name for files in that dir */
  int recurse; /* recurse into sub folders (indicate levels) */
  bool noupdate; /* exclude from update library function */
  bool exclude; /* exclude this path from scraping */
  bool m_allExtAudio; /* treat all audio files in video directory as external tracks */
} SScanSettings;

  class CVideoInfoScanner : public CInfoScanner
  {
  public:
    CVideoInfoScanner();
    ~CVideoInfoScanner() override;

    /*! \brief Retrieve any artwork associated with an item
     \sa CVideoInfoScannerArt::GetArtwork
     */
    void GetArtwork(CFileItem* pItem,
                    ADDON::ContentType content,
                    bool bApplyToDir = false,
                    bool useLocal = true,
                    const std::string& actorArtPath = "",
                    CVideoInfoScannerArt::UseRemoteArtWithLocalScraper useRemoteArt =
                        CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::YES,
                    const CFileItem* mediaItem = nullptr) const
    {
      m_art.GetArtwork(pItem, content, bApplyToDir, useLocal, actorArtPath, useRemoteArt,
                       mediaItem);
    }

    /*! \brief Scan a folder using the background scanner
     \param strDirectory path to scan
     \param scanAll whether to scan everything not already scanned (regardless of whether the user normally doesn't want a folder scanned.) Defaults to false.
     */
    void Start(const std::string& strDirectory, bool scanAll = false);
    void Stop();

    /*! \brief Add a set to the database.
     \param set CSetInfoTag to add to the database.
     \return true if successful, false otherwise.
     */
    bool AddSet(const CSetInfoTag& set);

    /*! \brief Add an item to the database.
     \param pItem item to add to the database.
     \param scraper scraper used for the lookup.
     \param videoFolder whether the video is represented by a folder (single movie per folder). Defaults to false.
     \param useLocal whether to use local information for artwork etc.
     \param showInfo pointer to CVideoInfoTag details for the show if this is an episode. Defaults to nullptr.
     \param libraryImport Whether this call belongs to a full library import or not. Defaults to false.
     \param contentOverride content type of the item. Defaults to CONTENT_NONE (which is ignored).
     \param idEpisode the episode in the library that this one is written to. Defaults to -1 (none).
     \param sharesFile whether the file of an episode lists others too. Defaults to false.
     \return database id of the added item, or -1 on failure.
     */
    long AddVideo(CFileItem* pItem,
                  const ADDON::ScraperPtr& scraper,
                  bool videoFolder = false,
                  bool useLocal = true,
                  const CVideoInfoTag* showInfo = nullptr,
                  bool libraryImport = false,
                  ADDON::ContentType contentOverride = ADDON::ContentType::NONE,
                  int idEpisode = -1,
                  bool sharesFile = false);

    /*! \brief Retrieve information for a list of items and add them to the database.
     \param items list of items to retrieve info for.
     \param bDirNames whether we should use folder or file names for lookups.
     \param content type of content to retrieve.
     \param useLocal should local data (.nfo and art) be used. Defaults to true.
     \param pURL an optional URL to use to retrieve online info.  Defaults to nullptr.
     \param fetchEpisodes whether we are fetching episodes with shows. Defaults to true.
     \param pDlgProgress progress dialog to update and check for cancellation during processing.  Defaults to nullptr.
     \return true if we successfully found information for some items, false otherwise
     */
    bool RetrieveVideoInfo(const CFileItemList& items,
                           bool bDirNames,
                           ADDON::ContentType content,
                           bool useLocal = true,
                           CScraperUrl* pURL = nullptr,
                           bool fetchEpisodes = true,
                           CGUIDialogProgress* pDlgProgress = nullptr);

    /*! \brief Leave adding the extras of the movies RetrieveVideoInfo() adds to AddMovieExtras(). A
     refresh may have to move the old versions and extras of a movie to one it joins first, as they
     must be its own for those already there to be seen.
     */
    void DeferMovieExtras() { m_deferMovieExtras = true; }

    /*! \brief The paths of the videos RetrieveVideoInfo() added, or added again to their movie */
    std::vector<std::string> GetAddedPaths() const
    {
      std::vector<std::string> paths;
      for (const auto& item : m_summary.added)
        paths.emplace_back(item.path);
      return paths;
    }

    //! A movie, music video or episode in the library that is read again in place. It keeps its id,
    //! and a movie its versions and extras. One on a disc moves to the playlist that is chosen for
    //! it, of which the disc's others are versions.
    struct ItemInPlace
    {
      int id{-1};
      //! Whether another movie is on its disc, which can then be taken for either, or the disc
      //! isn't there. So the movie stays on its file whatever playlist its nfo names, and joins no
      //! movie its nfo makes it a version of.
      bool staysOnFile{false};
      //! Whether its nfo only gives it a play count and last played date if it wasn't watched, and
      //! a resume point if it has none
      bool keepsWatched{false};
    };

    //! A tv show in the library that is read again in place, or episodes of it, which all keep
    //! their ids. RetrieveVideoInfo() is given the show's folders.
    struct ShowInPlace
    {
      //! The show, until it is written, or -1 if only episodes of it are read again
      int id{-1};
      //! The episodes, or none to leave them, and the show its tags and art
      std::optional<std::set<int>> episodes{};
      //! The season they are of, if only that is refreshed, until its art is read again too
      std::optional<int> season{};
    };

    using RefreshedItem = std::variant<std::monostate, ItemInPlace, ShowInPlace>;

    //! \brief The item that is refreshed, which is the only one RetrieveVideoInfo() is given
    void SetRefreshed(RefreshedItem item) { m_refreshed = std::move(item); }

    /*! \brief Look the videos up with these scrapers, as CVideoDatabase::GetScraperForPath()
     cached them, so that the details already read with them are read from their cache.
     */
    void UseScrapers(const CVideoDatabase::ScraperCache& scrapers)
    {
      m_scraperCache.insert(scrapers.begin(), scrapers.end());
    }

    /*! \brief Look the movies, tv shows or music videos up by these ids with a python scraper,
     rather than search for them.
     */
    void LookUpBy(const ADDON::CScraper::UniqueIDs& uniqueIDs) { m_uniqueIDs = uniqueIDs; }

    /*! \brief Use the url RetrieveVideoInfo() is given for a movie rather than an id in its name,
     as a search has found it, or the user has chosen it there.
     */
    void PreferUrl() { m_preferUrl = true; }

    /*! \brief Add the extras of a refreshed movie: those its discs name, and those of the extras
     folders beside it, which a scan finds as it lists the movie's folders.
     \param dbId the movie, once its versions and extras are its own
     \param useFolderNames whether the movie's folder names it (the scraper's "movies are in
     separate folders"), without which it has no extras folders
     */
    void AddMovieExtras(int dbId, bool useFolderNames);

    /*! \brief Whether to carry on after a lookup failed. A lookup with a progress dialog shows an
     error and stops; a scan in the background carries on without asking, as the failure is counted
     and its folder looked up again by the next scan.
     \param pDlgProgress the lookup's progress dialog, if it has one
     \return true to carry on
     */
    static bool DownloadFailed(CGUIDialogProgress* pDlgProgress);

    /*! \brief Update the set information from a SET.NFO in the Movie Set Information Folder
     Gets set details from the VideoInfoTag of a movie
     \param tag     info tag
     */
    static bool UpdateSetInTag(CVideoInfoTag& tag);

    static std::string GetMovieSetInfoFolder(const std::string& setTitle);

    /*! \brief Read the streamdetails of a stack of blurays that have their playlists chosen, as a
     scan does: those of the first and its external subtitles, with the duration of all.
     \param item the stack, which is given the streamdetails
     \return true if every part of it could be read
     */
    static bool ReadBlurayStack(CFileItem& item);

  protected:
    virtual void Process();
    std::pair<ScanComplete, ContentFound> DoScan(const std::string& strDirectory) override;

    InfoRet RetrieveInfoForTvShow(CFileItem* pItem,
                                  bool bDirNames,
                                  ADDON::ScraperPtr& scraper,
                                  bool useLocal,
                                  CScraperUrl* pURL,
                                  bool fetchEpisodes,
                                  CGUIDialogProgress* pDlgProgress);
    InfoRet RetrieveInfoForMovie(CFileItem* pItem,
                                 bool bDirNames,
                                 ADDON::ScraperPtr& scraper,
                                 bool useLocal,
                                 CScraperUrl* pURL,
                                 CGUIDialogProgress* pDlgProgress);

    /*!
     * \brief Get a movie's identifier (ex. "{tmdb=603}") from its filename or, failing that, from
     *        the name it is looked up by - its folder's name when folder names are used.
     * \param[in] item The movie
     * \param[in] dirNames Whether the movie is looked up by its folder's name
     * \param[in] filenameAttributes The attributes of the movie's filename
     * \param[out] identifierType The identifier's type (ex. "tmdb")
     * \param[out] identifier The identifier
     * \return true if an identifier was found
     */
    bool GetMovieIdentifier(const CFileItem& item,
                            bool dirNames,
                            const CFilenameAttributes& filenameAttributes,
                            std::string& identifierType,
                            std::string& identifier) const;
    InfoRet RetrieveInfoForMusicVideo(CFileItem* pItem,
                                      bool bDirNames,
                                      ADDON::ScraperPtr& scraper,
                                      bool useLocal,
                                      CScraperUrl* pURL,
                                      CGUIDialogProgress* pDlgProgress);
    /*!
     \param alreadyHasArt whether the show was just added with its art, its seasons' included,
     which isn't then worked out again
     */
    InfoRet RetrieveInfoForEpisodes(CFileItem* item,
                                    long showID,
                                    EPISODELIST& files,
                                    const ADDON::ScraperPtr& scraper,
                                    bool useLocal,
                                    CGUIDialogProgress* progress = nullptr,
                                    bool alreadyHasArt = false);

    /*! \brief Add a tv show, or write the one that is refreshed. If that turns out to be another
     show in the library, it is removed, to be added to that one with its episodes.
     */
    long AddTvShow(CFileItem* pItem,
                   const ADDON::ScraperPtr& scraper,
                   bool videoFolder,
                   bool useLocal);

    struct KnownEpisodes
    {
      std::vector<int> ids; //!< for each episode listed the one in the library, or -1
      //! Those that are refreshed which their file, given with them, no longer lists
      std::vector<std::pair<int, std::string>> unlisted;
    };

    /*! \brief Find the episodes that are refreshed among those that their files list
     \param files the episodes listed
     \param idShow the show they are of
     \param refreshed the episodes that are refreshed
     \return them, or nothing if the library can't be asked for them
     */
    std::optional<KnownEpisodes> FindKnownEpisodes(const EPISODELIST& files,
                                                   int idShow,
                                                   const std::set<int>& refreshed);

    /*! \brief Update the progress bar with the heading and line and check for cancellation
     \param progress CGUIDialogProgress bar
     \param heading string id of heading
     \param line1   string to set for the first line
     \return true if the user has cancelled the scanner, false otherwise
     */
    bool ProgressCancelled(CGUIDialogProgress* progress, int heading, const std::string &line1);

    /*! \brief Find a url for the given video using the given scraper
     \param title title of the video to lookup
     \param year year of the video to lookup
     \param scraper scraper to use for the lookup
     \param url [out] returned url from the scraper
     \param progress CGUIDialogProgress bar
     \return >0 on success, <0 on failure (cancellation), and 0 on no info found
     */
    int FindVideo(const std::string &title, int year, const ADDON::ScraperPtr &scraper, CScraperUrl &url, CGUIDialogProgress *progress);

    /*! \brief Find a url for the given video using the given scraper
     \param item the video to lookup
     \param scraper scraper to use for the lookup
     \param url [out] returned url from the scraper
     \param progress CGUIDialogProgress bar
     \return >0 on success, <0 on failure (cancellation), and 0 on no info found
     */
    int FindVideoUsingTag(CFileItem& item, const ADDON::ScraperPtr &scraper, CScraperUrl &url, CGUIDialogProgress *progress);

    /*! \brief Retrieve detailed information for an item from an online source, optionally supplemented with local data
     @todo sort out some better return codes.
     \param pItem item to retrieve online details for.
     \param uniqueIDs Unique IDs for additional information for scrapers.
     \param url URL to use to retrieve online details.
     \param scraper Scraper that handles parsing the online data.
     \param nfoFile if set, we override the online data with the locally supplied data. Defaults to nullptr.
     \param pDialog progress dialog to update and check for cancellation during processing. Defaults to nullptr.
     \return true if information is found, false if an error occurred, the lookup was cancelled, or no information was found.
     */
    bool GetDetails(CFileItem* pItem,
                    const ADDON::CScraper::UniqueIDs& uniqueIDs,
                    CScraperUrl& url,
                    const ADDON::ScraperPtr& scraper,
                    VIDEO::IVideoInfoTagLoader* nfoFile = nullptr,
                    CGUIDialogProgress* pDialog = nullptr);

    /*! \brief Extract episode and season numbers from a processed regexp
     \param reg Regular expression object with at least 2 matches
     \param episodeInfo Episode information to fill in.
     \param defaultSeason Season to use if not found in reg.
     \return true on success (2 matches), false on failure (fewer than 2 matches)
     */
    bool GetEpisodeAndSeasonFromRegExp(CRegExp &reg, EPISODE &episodeInfo, int defaultSeason);

    /*! \brief Extract episode air-date from a processed regexp
     \param reg Regular expression object with at least 3 matches
     \param episodeInfo Episode information to fill in.
     \return true on success (3 matches), false on failure (fewer than 3 matches)
     */
    bool GetAirDateFromRegExp(CRegExp &reg, EPISODE &episodeInfo);

    /*! \brief Extract episode title from a processed regexp
     \param reg Regular expression object with at least 1 match
     \param episodeInfo Episode information to fill in.
     \return true on success (1 match), false on failure (no matches)
     */
    bool GetEpisodeTitleFromRegExp(CRegExp& reg, EPISODE& episodeInfo);

    /*! \brief Retrieve a "fast" hash of the given directory recursively (if available)
     Performs a stat() on the directory, and uses modified time to create a "fast"
     hash of each folder. If no modified time is available, the create time is used,
     and if neither are available, an empty hash is returned.
     In case exclude from scan expressions are present, the string array will be appended
     to the md5 hash to ensure we're doing a re-scan whenever the user modifies those.
     \param directory folder to hash (recursively)
     \param excludes string array of exclude expressions
     \return the md5 hash of the folder
     */
    std::string GetRecursiveFastHash(const std::string &directory, const std::vector<std::string> &excludes) const;

    /*! \brief Decide whether a folder listing could use the "fast" hash
     Fast hashing can be done whenever the folder contains no scannable subfolders, as the
     fast hash technique uses modified time to determine when folder content changes, which
     is generally not propagated up the directory tree.
     \param items the directory listing
     \param excludes string array of exclude expressions
     \return true if this directory listing can be fast hashed, false otherwise
     */
    bool CanFastHash(const CFileItemList &items, const std::vector<std::string> &excludes) const;

    /*! \brief Queue a scanned directory to be cleaned, along with the paths holding its media
     A disc rip or archive is not anchored in the folder that was scanned but under a
     bluray:// or zip:// path of its own. Those are queued too, otherwise the clean never
     looks at them and media removed with the disc stays in the library.
     The video extras folders of the directory are queued too, as the scan adds their
     extras without scanning them as directories of their own.
     \param directory the directory that was scanned
     */
    void AddPathToClean(const std::string& directory);

    /*! \brief Process a series folder, filling in episode details and adding them to the database.
     @todo Ideally we would return InfoRet:HAVE_ALREADY if we don't have to update any episodes
     and we should return InfoRet::NOT_FOUND only if no information is found for any of
     the episodes. InfoRet::ADDED then indicates we've added one or more episodes.
     \param files the episode files to process.
     \param scraper scraper to use for finding online info
     \param showInfo information for the show.
     \param pDlgProcess progress dialog to update during processing.  Defaults to nullptr.
     \return InfoRet::ERROR on failure, InfoRet::CANCELLED on cancellation,
     InfoRet::NOT_FOUND if an episode isn't found, or InfoRet::ADDED if all episodes are added.
     */
    InfoRet OnProcessSeriesFolder(EPISODELIST& files,
                                  const ADDON::ScraperPtr& scraper,
                                  bool useLocal,
                                  const CVideoInfoTag& showInfo,
                                  CGUIDialogProgress* pDlgProgress = nullptr);

    enum class EpisodeResult
    {
      NO_MEDIA, //!< .nomedia file is present
      NO_FILES, //!< No episode candidate files found
      NO_EPISODES, //!< Episode candidate files found, but none could be parsed
      NOT_CHANGED, //!< No new episodes found (directory hash unchanged)
      FOUND_EPISODES //!< Episodes found
    };

    EpisodeResult EnumerateSeriesFolder(CFileItem* item, EPISODELIST& episodeList);
    bool ProcessItemByVideoInfoTag(const CFileItem *item, EPISODELIST &episodeList);

    std::pair<VersionConversionResult, int> ProcessVideoVersion(VideoDbContentType itemType,
                                                                int dbId,
                                                                int targetDbId = -1,
                                                                bool canBecomeDefault = true);
    static void RemovePartNumberFromTitle(int dbId,
                                          VideoDbContentType itemType,
                                          CVideoDatabase& db);

    /*!
     * \brief Add bluray playlists found for the same disc as movie and/or versions.
     * \param[in] blurayItems all candidate playlists found for the disc
     * \param[in] scraper scraper used for the lookup
     * \param[in] bDirNames whether directory names are used for identification
     * \param[in] useLocal whether to use local information for artwork etc.
     * \param[in] isEditionGiven whether their edition is that of an nfo, which a movie refreshed in
     * place takes too
     * \return InfoRet::INFO_ERROR on failure, InfoRet::ADDED if movie added, InfoRet::HAVE_ALREADY if versions added
     */
    InfoRet AddBlurayPlaylistVersions(const CFileItemList& blurayItems,
                                      const ADDON::ScraperPtr& scraper,
                                      bool bDirNames,
                                      bool useLocal,
                                      bool isEditionGiven = false);

    //! \brief The file of the movie that is refreshed in place, or nothing if none is
    std::string GetFileInPlace();

    //! \brief Whether the movie refreshed in place has an edition to keep on this file, as the user
    //! may have chosen it. That of another playlist isn't this one's.
    bool KeepsEdition(const std::string& path);

    std::pair<InfoType, std::unique_ptr<IVideoInfoTagLoader>> ReadInfoTag(
        CFileItem& item, const ADDON::ScraperPtr& scraper, bool lookInFolder, bool resetTag);

    //! Sticky - never reset, so a scanner instance is good for one scan only
    std::atomic<bool> m_bStop{false};
    bool m_scanAll;
    bool m_scanSubtree{false};

    //! Lookups so far that failed, rather than finding nothing. A directory in which one failed
    //! isn't hashed, so that the next scan tries it again.
    unsigned int m_failedLookups{0};

    //! What the scan did, logged once it has finished
    struct ScanSummary
    {
      enum class Type
      {
        MOVIE,
        VERSION, //!< of a movie
        TV_SHOW,
        EPISODE,
        MUSIC_VIDEO
      };

      struct Item
      {
        Type type;
        std::string path;
        std::string title; //!< of an item added
      };

      std::vector<Item> added;
      std::vector<Item> existing; //!< items in rescanned directories already in the library
      unsigned int unchangedDirectories{0};
      std::vector<Item> notFound;
      std::vector<Item> failed;
    };
    ScanSummary m_summary;

    SimilarVideoScanAction m_similarVideoAction{SimilarVideoScanAction::NONE};
    bool m_ignoreVideoExtras{false};

    //! Whether RetrieveVideoInfo() leaves a movie's extras to AddMovieExtras()
    bool m_deferMovieExtras{false};

    //! What is given to SetRefreshed(), of which that goes which has been dealt with
    RefreshedItem m_refreshed;

    //! The ids RetrieveVideoInfo() looks movies, tv shows and music videos up by, where it would
    //! otherwise search
    ADDON::CScraper::UniqueIDs m_uniqueIDs;

    //! Whether an id in a movie's name comes after the url RetrieveVideoInfo() is given
    bool m_preferUrl{false};

    //! Whether the folder a movie is in names it (the scraper's "movies are in separate folders")
    bool m_useFolderNames{false};

    CVideoDatabase m_database;
    std::set<int> m_pathsToClean;
    std::shared_ptr<CAdvancedSettings> m_advancedSettings;
    CVideoDatabase::ScraperCache m_scraperCache;

    //! The artwork side of the scan
    CVideoInfoScannerArt m_art;
    CVideoInfoScannerExtras m_extras{m_database, m_art};

    //! The file probed last, and its own streams, which its other episodes have too
    std::optional<std::pair<std::string, CStreamDetails>> m_lastProbed;
    //! The folders of the files the scan has listed itself, whose listings the directory cache holds
    //! as they were then \sa NoteListed()
    std::set<std::string, std::less<>> m_listedFolders;

  private:
    /*!
     * \brief Note the folders of the files a listing the scan has just taken holds, so that the
     * subtitles of a video in one are looked for in that listing, from the directory cache
     */
    void NoteListed(const CFileItemList& items);

    /*!
     * \brief Count an item that wasn't added in the summary, and log it as an event
     * \param[in] type What the item is
     * \param[in] path Path of the item
     * \param[in] failed Whether its lookup failed, rather than found nothing
     */
    void NotAdded(ScanSummary::Type type, const std::string& path, bool failed);
    void ReportSummary() const;

    /*!
     * \brief Remove paths that share missing ancestors with \p directory from the list of paths
     *        to scan
     * \param[in] directory The non-existent directory
     */
    void SkipRelatedDirectories(std::string_view directory);

    /*!
     * \brief Removes the directory and sub directories of \p directory from the paths to be
     *        scanned. Paths must end with a directory separator.
     * \param[in] directories List of paths
     * \param[in] directory Path of the directory to remove
     * \param[in] f function to execute before the removal of a path
     * \return number of elements removed
     */
    static size_t RemoveSubDirectories(std::set<std::string, std::less<>>& directories,
                                       std::string_view directory,
                                       std::function<void(const std::string&)> f);

    /*!
     * \brief Look for the name of an edition known to the library (ex. "Director's Cut") within the
     *        name of the folder holding a disc. The longest match wins, and a match at the very
     *        start of the folder name is ignored as that is a movie whose title is an edition name
     *        (ex. "The Final Cut (2004)") rather than a version of another movie.
     * \param[in] folderName Name of the folder holding the disc
     * \return The edition's name as held in the library, empty if none was recognised
     */
    std::string GetEditionFromFolderName(const std::string& folderName);

    mutable KODI::REGEXP::RegExpCache m_regexpCache;

    //! Editions known to the library, cached for the duration of a scan
    std::vector<std::string> m_videoVersionTypes;
    bool m_videoVersionTypesCached{false};
  };
  } // namespace KODI::VIDEO
