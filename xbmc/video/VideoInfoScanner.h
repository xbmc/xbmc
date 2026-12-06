/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItem.h"
#include "FileItemList.h"
#include "InfoScanner.h"
#include "Util.h"
#include "VideoDatabase.h"
#include "VideoManagerTypes.h"
#include "XBDateTime.h"
#include "addons/Scraper.h"
#include "addons/ScraperCalls.h"
#include "scan/ScanLookups.h"
#include "scan/ScanStats.h"
#include "scan/ScanWalk.h"
#include "scan/ScanWriteBatch.h"
#include "settings/VideoVersionsSettings.h"
#include "utils/RegExp.h"
#include "utils/StreamDetails.h"
#include "video/VideoInfoScannerArt.h"
#include "video/VideoInfoScannerExtras.h"
#include "video/VideoInfoScannerLookups.h"
#include "video/VideoInfoScannerStreams.h"
#include "video/VideoInfoScannerWalk.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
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
     \return database id of the added item, or -1 on failure.
     */
    long AddVideo(CFileItem* pItem,
                  const ADDON::ScraperPtr& scraper,
                  bool videoFolder = false,
                  bool useLocal = true,
                  const CVideoInfoTag* showInfo = nullptr,
                  bool libraryImport = false,
                  ADDON::ContentType contentOverride = ADDON::ContentType::NONE);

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

    /*! \brief Leave adding the extras of the movies RetrieveVideoInfo() adds to AddMovieExtras().
     A refresh adds a movie again before moving its old versions and extras to it, and they must
     be its own for those already there to be seen.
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

    /*! \brief Read the details of this movie again, which is still in the library and stays on its
     file, whatever playlist its nfo names. For one that shares its disc with another movie, as the
     disc can be taken for either.
     */
    void RefreshInPlace(int dbId) { m_movieInPlace = dbId; }

    /*! \brief Look the videos up with these scrapers, as CVideoDatabase::GetScraperForPath()
     cached them, so that the details already read with them are read from their cache.
     */
    void UseScrapers(const CVideoDatabase::ScraperCache& scrapers)
    {
      m_scraperCache.insert(scrapers.begin(), scrapers.end());
    }

    /*! \brief Look the movies or tv shows up by these ids with a python scraper, rather than search
     for them.
     */
    void LookUpBy(const ADDON::CScraper::UniqueIDs& uniqueIDs) { m_uniqueIDs = uniqueIDs; }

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

  protected:
    virtual void Process();
    //! \brief Have the library's files whose streams are unknown read once the scan is done, the
    //! files it left to probe among them, unless it was stopped
    void ReadDeferredStreams();
    std::pair<ScanComplete, ContentFound> DoScan(const std::string& strDirectory) override;

    //! \brief The name of the video source holding \p folder, else the folder's own name
    static std::string SourceName(const std::string& folder);

    struct ItemLookups;
    //! \brief A directory a scan visits, from its listing to its record
    struct DirectoryScan
    {
      std::string path;
      SScanSettings settings;
      ADDON::ScraperPtr info;
      ADDON::ContentType content{ADDON::ContentType::NONE};
      bool foundDirectly{false};
      //! Whether planning it took it out of the paths to scan
      bool wasToScan{false};
      //! Whether its settings had changed since it was planned when its turn came
      bool outOfDate{false};
      //! Whether it has nothing to scan, as one excluded or holding .nomedia, or unchanged by its time.
      //! It is kept so that its settings are looked at again in its turn.
      bool leftAlone{false};
      //! Whether planning it counted it as unchanged
      bool countedUnchanged{false};
      //! The content changes counted as it was planned, for the records of the folders of extras and of
      //! discs it holds
      unsigned int contentChanges{0};
      bool isPlugin{false};
      bool isArchive{false};
      CFileItemList items;
      //! Whether its listing is unchanged, so that its items aren't looked up
      bool skip{false};
      //! What is recorded for the directory once its items have been added
      std::optional<SCAN::FolderRecord> newRecord;
      //! Whether an archive in it couldn't be listed, which leaves it unrecorded so that the next
      //! scan lists it again
      bool archiveLeftOut{false};
      std::vector<std::string> extrasFolders;
      bool extrasAddedAgain{false};
      bool foundSomething{false};
      bool lookupFailed{false};
      //! Whether it holds nothing but folders to scan, and so takes no share of the progress
      bool leftOut{false};
      //! The folders it holds that the bar didn't know, and counted as found
      size_t found{0};
      //! Whether the discs in its folders of extras are queued to be read ahead
      bool extrasReadAhead{false};
      //! The folders it holds to scan, by path, planned before its turn so that their movies are
      //! looked up ahead
      std::vector<std::pair<std::string, std::unique_ptr<DirectoryScan>>> plannedAhead;
      std::unique_ptr<ItemLookups> lookups;
    };

    /*! \brief The first part of DoScan(): whether a directory is scanned, its listing and its items
     \param inTurn whether the folders before it have all been added, as for DoScan(), so that the
     progress title can name it while it is listed
     */
    std::unique_ptr<DirectoryScan> PlanDirectory(const std::string& strDirectory,
                                                 bool inTurn = false);
    //! \brief Whether a directory was given another scraper or other settings since it was planned, so
    //! that what was planned isn't scanned
    bool IsOutOfDate(const DirectoryScan& scan);
    //! \brief Whether a directory out of date is left to a scan of what it holds now, rather than planned
    //! again: one planned for other content, or that is part of a tv show
    bool IsLeftToItsContent(const DirectoryScan& scan);
    //! \brief Scan a directory out of date again, as DoScan() does, unless it is left to its content
    ScanComplete ScanAgain(const DirectoryScan& scan);
    //! \brief Take back what planning a directory, and those it planned ahead, did for the scan, so
    //! that it can be planned again
    void TakeBackPlan(const DirectoryScan& scan);
    //! \brief The second part of DoScan(): the directory's items looked up and added
    void RetrieveDirectory(DirectoryScan& scan);
    void SetUpLookups(const DirectoryScan& scan, ItemLookups& batch);
    //! \brief Name a directory's content, scraper and source in the progress title as its items
    //! are added, or as it is planned in its turn, not as it is planned ahead, which may be while
    //! those of the folders before it still are
    void SetProgressTitle(const DirectoryScan& scan) const;
    void EndRetrieve(DirectoryScan& scan, bool foundSomething, unsigned int failedLookups);
    //! \brief The last part of DoScan(): extras, discs, the folders below and the record
    std::pair<ScanComplete, ContentFound> FinishDirectory(DirectoryScan& scan);
    void RemoveExtrasFolder(const std::string& folder);
    void QueueExtrasFolder(DirectoryScan& scan, const std::string& folder);

    //! \brief Whether a directory is scanned with the folders beside it, its movies looked up
    //! alongside theirs
    bool CanScanAlongside(const DirectoryScan& scan) const;
    //! \brief Whether an item of a directory is a folder of extras, added to its movie
    bool AddsAsExtras(const DirectoryScan& scan, const CFileItem& item);
    //! \brief Whether an item of a directory is a folder it scans with those beside it
    bool IsScannedAlongside(const DirectoryScan& scan,
                            const CFileItem& item,
                            bool addAsExtras) const;
    /*! \brief Plan the folders a directory holds to scan, where they are few, as those of a movie's
     discs are, so that their movies are looked up with those of the folders beside it
     \param budget how many more folders may be planned ahead, the folders below them included
     */
    void PlanAhead(DirectoryScan& scan, size_t& budget);
    //! \brief The folders a directory stands for: itself and those it planned ahead
    static size_t CountPlanned(const DirectoryScan& scan);

    /*!
     \brief Count the folders a directory holds to scan, which its listing has found, and leave the
     directory out of the progress where it holds nothing else
     */
    void CountFoldersFound(DirectoryScan& scan);
    void FolderFinished();
    //! \brief Show the progress of the whole scan \param share how much of the folder in hand is done
    void ReportProgress(float share = 0.f);

    /*! \brief Folders beside each other scanned together: their movies are looked up alongside each
     other, and each folder is finished once its own are added. One holding folders to scan scans
     them as it finishes, in a run of its own, while the look-ups of those after it go on; the movies
     of those it planned ahead are looked up before its turn.
     */
    struct AlongsideBatch
    {
      std::vector<std::unique_ptr<DirectoryScan>> folders;
      struct Entry
      {
        DirectoryScan* scan;
        //! Which of the folders the entry is, where it is added here rather than only looked up
        std::optional<size_t> folder;
        std::optional<size_t> item;
      };
      std::vector<Entry> entries;
      //! The lookups failed before a folder's items were added, against which its own are counted
      std::vector<std::optional<unsigned int>> failedLookups;
      //! The index in the run of its first entry
      size_t first{0};
      //! Whether it sets up folders in its turn, whose discs are queued then
      bool setsUpFoldersInItsTurn{false};
    };
    //! \brief Have the movies of a batch looked up in a run, after those of the batches added before
    void AddAlongside(SCAN::CScanLookups::CRun& run, AlongsideBatch& batch);
    /*! \brief Add the folders of a batch as their movies are looked up, once the batches added
     before it are added
     \return false where the run ended first, as the scan stopped: no batch after it is added
     */
    bool HandBackAlongside(SCAN::CScanLookups::CRun& run, AlongsideBatch& batch);

    //! \brief What AddVideo() reads before it writes a video: from the file system, never from
    //! the database, so that it can be read for several videos alongside each other
    struct PreparedVideo
    {
      ADDON::ContentType content{ADDON::ContentType::NONE};
      CVideoInfoScannerArt::UseRemoteArtWithLocalScraper useRemoteArt{
          CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::YES};
      std::string path;
      //! The edition that an nfo gives a movie refreshed in place
      std::string editionInPlace;
      KODI::ART::Artwork art;
      KODI::ART::SeasonsArtwork seasonArt;
      //! The dates added of the file, or the show's folders, where nothing gives them
      std::vector<std::pair<std::string, CDateTime>> datesAdded;
      //! A measurement of the picture's shape that found nothing, stored too so that the file isn't
      //! measured again
      std::optional<GEOMETRY::ContentGeometryRecord> unreadGeometry;
    };

    /*! \brief The first half of AddVideo(): the item's playlist, art, streams, trailer and date added
     \param regexps the cache of regular expressions of the thread preparing the item
     \param lastProbed the file the thread probed last, and its own streams
     */
    PreparedVideo PrepareVideo(
        CFileItem* pItem,
        const ADDON::ScraperPtr& scraper,
        bool videoFolder,
        bool useLocal,
        const CVideoInfoTag* showInfo,
        bool libraryImport,
        ADDON::ContentType contentOverride,
        KODI::REGEXP::RegExpCache& regexps,
        std::optional<std::pair<std::string, CStreamDetails>>& lastProbed) const;

    /*!
     \brief The second half of AddVideo(): the item written in one transaction, and announced
     \param batch where given, the item is written in the batch's transaction, and counted and
     announced once that is committed
     */
    long WriteVideo(CFileItem* pItem,
                    const PreparedVideo& video,
                    bool videoFolder,
                    const CVideoInfoTag* showInfo,
                    bool libraryImport,
                    SCAN::CScanWriteBatch* batch = nullptr);

    struct ShowLookup;
    /*! \param lookup the show as it was looked up already, or nullptr to look it up now
     */
    InfoRet RetrieveInfoForTvShow(CFileItem* pItem,
                                  bool bDirNames,
                                  ADDON::ScraperPtr& scraper,
                                  bool useLocal,
                                  CScraperUrl* pURL,
                                  bool fetchEpisodes,
                                  CGUIDialogProgress* pDlgProgress,
                                  ShowLookup* lookup = nullptr);
    /*!
     \brief How many threads a scan looks videos up on: enough to keep a scraper busy while up to
     SCAN::CScanProbes::ProbesAtOnce() of them probe, and others read. <videoscanner><lookupthreads> in
     advancedsettings.xml, else 8.
     */
    static size_t LookUpThreads();
    //! \brief How many shows of a source are looked up ahead of their episodes:
    //! <videoscanner><showsahead> in advancedsettings.xml, else 8
    static size_t ShowsLookedUpAhead();
    //! \brief How many discs are read at once ahead of the scan: <videoscanner><discreaders> in
    //! advancedsettings.xml, else 2. Twice as many may be read and not yet reached.
    static size_t DiscReaders();
    //! \brief What each of the scan's disc readers takes for as long as it lives: a library connection
    static std::shared_ptr<void> DiscReaderScope();

    /*! \brief What looking a video up found, for the scan thread to add. A video is looked up ahead
     on a thread of its own, or in its turn on the scan thread, by the same functions.
     */
    struct VideoLookup
    {
      //! Held as the look-up of its kind (MovieLookup, ShowLookup) \sa ItemLookups::lookups
      virtual ~VideoLookup();

      bool done{false};
      InfoType nfoResult{InfoType::NONE};
      std::unique_ptr<IVideoInfoTagLoader> loader;
      //! The video as its nfo has it, or as the scraper has it where it was found
      CFileItem item;
      //! Whether the scraper found the video and its details were read
      bool found{false};
      //! What the scraper's search returned, where the video was searched for
      std::optional<int> searchResult;
      bool searchFound{false};
      //! The title of the url its details were read from, where it has one
      std::string urlTitle;
    };

    //! \brief What a video is looked up by, besides its name and its nfo
    struct LookupRequest
    {
      //! The url of its details, as a refresh gives where the user chose a search result
      const CScraperUrl* url{nullptr};
      //! Whether a show's episode guide is fetched with it, rather than by its episodes
      bool fetchGuide{true};
      //! Whether a full nfo is all a show needs, which it isn't where the show is already in the
      //! library and only a season of it is refreshed: the show is then looked up again
      bool fullNfoIsTheShow{true};
      //! Waits until the scraper may be asked for the video's details, where it can't be at once
      //! \return false where the scan stopped first
      std::function<bool()> waitForDetails{};
    };

    //! \brief Show what a video was found as, in the progress shown, wherever it was looked up
    void ShowFound(const VideoLookup& lookup, CGUIDialogProgress* pDlgProgress);

    //! \brief What looking a movie up found, for RetrieveInfoForMovie() to add
    struct MovieLookup : VideoLookup
    {
      std::string edition;
      bool setUpdated{false};
      std::optional<PreparedVideo> prepared;
    };

    /*! \param lookup the movie as it was looked up already, or nullptr to look it up now
     */
    InfoRet RetrieveInfoForMovie(CFileItem* pItem,
                                 bool bDirNames,
                                 ADDON::ScraperPtr& scraper,
                                 bool useLocal,
                                 CScraperUrl* pURL,
                                 CGUIDialogProgress* pDlgProgress,
                                 MovieLookup* lookup = nullptr);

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

    //! \brief Whether a movie can be looked up on a thread of its own: not one a refresh looks up
    //! by its ids
    bool CanLookUpMovieAlongside(const CFileItem& item) const;

    //! UpdateSetInTag(), with each set's information folder read once for the scan
    bool UpdateMovieSet(CVideoInfoTag& tag) const;

    static bool UpdateSetInTag(CVideoInfoTag& tag,
                               const CVideoInfoScannerArt::MovieSetFolder& folder);

    /*! \brief The part of RetrieveInfoForMovie() that reads the movie's nfo, asks the scraper and
     prepares the movie, which neither writes to the database nor shows a dialog. A disc is prepared
     as it is added, as its playlists are chosen with those the library already has.
     */
    void LookUpMovie(const CFileItem& source,
                     bool bDirNames,
                     const ADDON::ScraperPtr& info2,
                     bool useLocal,
                     bool useFolderNames,
                     const LookupRequest& request,
                     MovieLookup& lookup) const;

    /*! \brief What a video is looked up as, which decides where its name may give an identifier the
     scraper can look it up by, and whether it is looked up by the ids a refresh gives
     */
    enum class LookupKind
    {
      //! By an identifier in its file's name, else in its folder's where folder names are used; by
      //! a refresh's ids instead, where it gives them and no url
      MOVIE,
      //! By a refresh's ids, where it gives them and no url; else by an identifier in its folder's,
      //! or its nfo's, title
      TV_SHOW,
      //! By an identifier in its folder's, or its nfo's, title
      MUSIC_VIDEO,
    };

    /*! \brief The part of a look-up that finds the video with the scraper and reads its details: by
     a refresh's ids or an identifier its name gives, by the url its nfo or a refresh gives, or by
     searching for its title, as the look-up's nfo result has it. A search is recorded in the
     look-up.
     \param item the video as its nfo has it
     \param request what it is looked up by: the url of its details a refresh gives, which its nfo's
     url replaces, and what to wait for before its details are read
     \param[in,out] found the video, with its details where they were read
     \return whether the video was found and its details read
     */
    bool FindVideo(const CFileItem& source,
                   const CFileItem& item,
                   LookupKind kind,
                   bool bDirNames,
                   const ADDON::ScraperPtr& info2,
                   const LookupRequest& request,
                   VideoLookup& lookup,
                   CFileItem& found,
                   KODI::REGEXP::RegExpCache& regexps) const;

    /*! \brief What a look-up that didn't find its video means, as decided on what its search
     returned: the scan stopped, or the video not found
     */
    InfoRet LookupNotFound(const VideoLookup& lookup, CGUIDialogProgress* pDlgProgress);

    //! \brief A show's episode guide as it was fetched with the show
    struct FetchedGuide
    {
      EPISODELIST episodes;
      //! The seasons it was asked for, those of the show's files then; all where none
      std::set<int> seasons;
    };

    //! \brief What looking a show up found on a thread of its own, for RetrieveInfoForTvShow() to add
    struct ShowLookup : VideoLookup
    {
      //! The show's episode guide, where it could be fetched
      std::optional<FetchedGuide> guide;
    };

    /*! \brief The part of RetrieveInfoForTvShow() that reads the show's nfo, asks the scraper for it
     and fetches its episode guide, which neither writes to the database nor shows a dialog. The
     guide is asked for the seasons of the show's files, which are listed for it.
     */
    void LookUpShow(const CFileItem& source,
                    bool bDirNames,
                    const ADDON::ScraperPtr& info2,
                    bool useLocal,
                    const LookupRequest& request,
                    ShowLookup& lookup);
    /*! \brief The seasons a show's guide is asked for: those of the episodes its files are, as its
     episodes ask for, from listings kept for them
     \return all seasons (none) where an episode is matched by its date or title, nothing where no
     file is an episode
     */
    std::optional<std::set<int>> SeasonsOnDisk(const std::string& show,
                                               KODI::REGEXP::RegExpCache& regexps);

    /*! \brief The part of RetrieveInfoForMusicVideo() that reads the music video's nfo and asks the
     scraper for it, which neither writes to the database nor shows a dialog.
     */
    void LookUpMusicVideo(const CFileItem& source,
                          bool bDirNames,
                          const ADDON::ScraperPtr& info2,
                          bool useLocal,
                          const LookupRequest& request,
                          VideoLookup& lookup) const;

    //! \brief Have what the handler of a directory's items reads ahead of their look-ups read: the
    //! discs of its movies. Virtual, so that a test can see the order they are queued in.
    virtual void ReadDiscsAhead(const ItemLookups& batch);
    //! \brief Have the discs in a directory's folders of extras read ahead
    void ReadExtrasDiscsAhead(DirectoryScan& scan);
    //! \brief Read what adding a disc's movie reads of the disc, into the disc cache
    void ReadMovieDisc(const CFileItem& movie) const;
    //! \brief Read what adding a folder of extras reads of the discs in it, into the disc cache
    void ReadExtrasDiscs(const std::string& folder) const;
    //! \brief Have the discs of a show's episodes read ahead, in the order the episodes are added
    void ReadEpisodeDiscsAhead(const std::vector<std::string>& discs);
    /*! \brief The discs of a show new to the scan, in the order its episodes are added, from the
     listings EnumerateSeriesFolder() then lists the show from
     */
    std::vector<std::string> ShowDiscs(const std::string& show);
    //! \brief Read what choosing the playlists of a disc's episodes reads, into the disc cache
    void ReadEpisodeDisc(const std::string& disc) const;

    //! \brief The edition a movie's file or folder name gives
    std::string MovieEdition(const CFileItem& item,
                             bool bDirNames,
                             bool useFolderNames,
                             KODI::REGEXP::RegExpCache& regexps) const;

    class IScanHandler;

    //! \brief The items of a directory RetrieveVideoInfo() looks up and adds
    struct ItemLookups
    {
      const CFileItemList* items{nullptr};
      bool bDirNames{false};
      ADDON::ContentType content{ADDON::ContentType::NONE};
      bool useLocal{true};
      CScraperUrl* pURL{nullptr};
      bool fetchEpisodes{true};
      CGUIDialogProgress* pDlgProgress{nullptr};
      //! Whether the folder a movie is in names it, for the items of this directory
      bool useFolderNames{false};
      CVideoDatabase::FolderMovies folderMovies;
      struct Candidate
      {
        ADDON::ScraperPtr info2;
        //! The handler of its kind, that of its scraper's content, if it has one
        IScanHandler* handler{nullptr};
        //! Whether it is looked up ahead of its turn, on a look-up thread
        bool lookUpAhead{false};
      };
      std::vector<std::optional<Candidate>> candidates;
      //! The look-ups of the items looked up ahead, as their handlers made them; null for the others
      std::vector<std::unique_ptr<VideoLookup>> lookups;
      //! Waited on, and moved on, by the look-ups, which only read the rest
      mutable ADDON::CShowOrder showOrder;
      //! Whether a show is looked up in its turn, as those before it don't move showOrder on
      bool showsInTurn{false};
      bool foundSomeInfo{false};
      std::vector<int> seenPaths;
    };

    //! \brief Which of the items are looked up, and with which scraper, before any is
    void PlanLookups(ItemLookups& batch);
    //! \brief Look an item up, on any thread \param place its place in the run looking it up
    void LookUpItem(ItemLookups& batch, size_t i, size_t place) const;
    //! \brief Add an item once it is looked up \return false to look up no more
    bool HandBackItem(ItemLookups& batch, size_t i);
    //! \brief HandBackItem(), after which the details of the shows looked up ahead may be read
    bool HandBackInOrder(ItemLookups& batch, size_t i);
    void EndLookups(ItemLookups& batch);

    /*! \brief The details the scraper has for an item, read by \p uniqueIDs, else from \p url, and
     overridden by what \p loader, the item's nfo, gives where it isn't null
     */
    bool LookUpDetails(CFileItem& item,
                       const ADDON::CScraper::UniqueIDs& uniqueIDs,
                       CScraperUrl& url,
                       const ADDON::ScraperPtr& scraper,
                       VIDEO::IVideoInfoTagLoader* loader) const;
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
                                    bool alreadyHasArt = false,
                                    const FetchedGuide* guide = nullptr);

    /*! \brief Update the progress bar with the heading and line and check for cancellation
     \param progress CGUIDialogProgress bar
     \param heading string id of heading
     \param line1   string to set for the first line
     \return true if the user has cancelled the scanner, false otherwise
     */
    bool ProgressCancelled(CGUIDialogProgress* progress, int heading, const std::string &line1);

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
                                  CGUIDialogProgress* pDlgProgress = nullptr,
                                  const FetchedGuide* fetchedGuide = nullptr);

    //! \brief A show's episode guide, fetched by the first of its episodes that needs it, unless it
    //! was fetched with the show
    struct EpisodeGuide
    {
      std::mutex lock;
      bool fetched{false};
      bool failed{false};
      EPISODELIST episodes;
    };

    //! \brief An episode a look-up found, to be written in its turn
    struct FoundEpisode
    {
      //! The listed episode it was found for, which, as a reference, can't be left out
      const EPISODE& source;
      CFileItem item;
      bool isFolder{false};
      bool useLocal{true};
      //! Whether its playlist is chosen when it is added, after those of the episodes before it
      bool resolvePlaylist{false};
      std::optional<PreparedVideo> prepared{};
    };

    //! \brief What looking up the episodes of a file found, for the scan thread to add
    struct EpisodeLookup
    {
      std::vector<FoundEpisode> found;
      unsigned int failedLookups{0};
      //! The files of the episodes not added, and whether as their lookup failed
      std::vector<std::pair<std::string, bool>> notAdded;
    };

    //! \brief What the look-ups of a show's episodes share
    struct EpisodeLookups
    {
      const ADDON::ScraperPtr& scraper;
      bool useLocal;
      const CVideoInfoTag& showInfo;
      //! How many of the episodes looked for each file holds
      const std::unordered_map<std::string, int>& episodesOfFile;
      //! The seasons the guide is fetched for, all where empty
      const std::set<int>& seasons;
      EpisodeGuide& guide;
      CGUIDialogProgress* pDlgProgress;
    };

    /*! \brief Look the episodes of a file up, on any thread: their nfo, their entries in the show's
     guide and their details, and prepare those not on a disc, which neither writes to the database
     nor, but for the guide's fetch where the show has a dialog, shows a dialog
     \param files the file's episodes, in the order listed
     */
    void LookUpEpisodes(const EpisodeLookups& show,
                        const std::vector<EPISODELIST::const_iterator>& files,
                        EpisodeLookup& lookup) const;

    enum class EpisodeResult
    {
      NO_MEDIA, //!< .nomedia file is present
      NO_FILES, //!< No episode candidate files found
      NO_EPISODES, //!< Episode candidate files found, but none could be parsed
      NOT_CHANGED, //!< No new episodes found (its folders' records unchanged)
      FOUND_EPISODES //!< Episodes found
    };

    EpisodeResult EnumerateSeriesFolder(CFileItem* item, EPISODELIST& episodeList);

    //! \brief Add a folder asked for, and the library's paths below it, to those to scan
    void AddPathsToScan(const std::string& folder);

    //! \brief Take in content set on a path, or removed, since the scan read the path table
    void RefreshContent();
    /*! \brief The episodes of the files listed for a show, of which a disc structure gives its index
     \return whether any of the files could hold an episode
     */
    bool EnumerateShowFiles(CFileItemList& items, EPISODELIST& episodeList)
    {
      return EnumerateShowFiles(items, episodeList, m_regexpCache);
    }
    //! \brief As above, with a cache of the regular expressions of its own, as a look-up's thread has
    bool EnumerateShowFiles(CFileItemList& items,
                            EPISODELIST& episodeList,
                            KODI::REGEXP::RegExpCache& regexps);

    //! \brief As CVideoDatabase::GetScraperForPath(), from the rows of the path table the scan read
    ADDON::ScraperPtr ScraperForPath(const std::string& path,
                                     SScanSettings& settings,
                                     bool& foundDirectly);
    ADDON::ScraperPtr ScraperForPath(const std::string& path)
    {
      SScanSettings settings;
      bool foundDirectly{false};
      return ScraperForPath(path, settings, foundDirectly);
    }
    bool IsContentRoot(const std::string& folder);
    //! \brief Whether the content of a folder, taken in as it is now, is another than \p content
    bool ContentChanged(const std::string& folder, ADDON::ContentType content);
    /*! \brief Whether a folder listed for other content is part of a tv show now, as its source was
     given tv shows since. It is left to the scan of those, as it would be looked up as a show of its
     own. One with content set on it is a show, and so is a folder of a source of shows.
     */
    bool IsPartOfAShow(const std::string& folder);

    /*! \brief A digest of everything that changes what a folder is scanned for, which its record is
     stored with, so that a folder scanned otherwise before is scanned again
     \param folder the folder, with a slash at its end
     \return the digest, empty where the folder has no content
     */
    std::string FolderSettings(const std::string& folder) { return FolderSettingsOf(folder).scan; }

    //! The digests of a folder's settings: as this scan has them, and as one adding extras has them
    struct FolderSettingsDigests
    {
      std::string scan;
      std::string addingExtras;
    };
    //! \brief The digests of a folder's settings, each empty where the folder has no content
    const FolderSettingsDigests& FolderSettingsOf(const std::string& folder);
    //! \brief The digest of a folder's settings, given whether extras are ignored
    std::string FolderSettingsDigest(const ADDON::CScraper& scraper,
                                     const SScanSettings& settings,
                                     bool extrasIgnored) const;

    //! \brief The listing of a folder, taken unless the scan took it already. Where the listing
    //! gives a subfolder its own time (ListedTimeIsOwn()), that time is kept for FolderTime().
    //! Taken on the scan's thread, and on a look-up's for a show looked up ahead. Virtual, so that a
    //! test can fail one.
    virtual std::shared_ptr<const SCAN::CDirectorySnapshot> Snapshot(const std::string& folder);

    //! \brief The modified time of a folder, as its parent's listing gave it or read now: the first
    //! kept, where two threads read it at once
    std::optional<int64_t> FolderTime(const std::string& folder);
    static std::optional<int64_t> ReadModifiedTime(const std::string& path);

    /*!
     \brief Whether a listing gives each of its folders the folder's own modified time, so that
     FolderTime() needn't read it again: an NFS listing does (with libnfs's directory cache off).
     Elsewhere a folder's time in its parent's listing can lag behind its own, as on NTFS after a
     file is added to it, so it is read from the folder itself.
     */
    virtual bool ListedTimeIsOwn(const std::string& folder) const;

    //! \brief Whether a folder is an extras folder, or is below one
    static bool IsInVideoExtrasFolder(const std::string& folder);
    //! \brief Whether a folder of this name is part of the disc structure of the folder holding it
    static bool IsDiscStructureFolder(std::string_view name);
    //! \brief Whether a file of this name is a disc's index: INDEX.BDMV on a Blu-ray, INDEX.BDM on
    //! an AVCHD disc
    static bool IsDiscIndex(std::string_view name);
    //! \brief Whether a folder is a show's disc structure folder holding the disc's index, below
    //! which are only the disc's playlists and streams
    bool HoldsDiscIndex(const SCAN::CDirectorySnapshot& snapshot) const;

    /*! \brief The folders of a listing that a scan looks into: neither hidden, nor an extras folder
     a scan for movies ignores, nor part of the disc it holds (but in an extras folder, whose extras
     are added from every folder below it), nor excluded.
     \param tvShow whether the listing is of a show's folder, whose walk looks into a disc structure
     down to the disc's index, and none of whose folders is excluded, as its episodes are tested by
     their own paths
     */
    std::vector<std::string> ScannedSubfolders(const SCAN::CDirectorySnapshot& snapshot,
                                               const std::vector<std::string>& excludes,
                                               bool tvShow = false);

    //! \brief A record of a folder from its listing
    SCAN::FolderRecord RecordOf(const std::string& folder,
                                const SCAN::CDirectorySnapshot& snapshot,
                                const std::vector<std::string>& excludes,
                                bool tvShow = false);
    /*! \brief The record stored of a folder. Where this scan ignores extras, one stored by a scan
     adding them is taken for its own.
     */
    std::optional<SCAN::FolderRecord> StoredRecord(const std::string& folder);
    //! \brief The record of a folder, where it shows the folder unchanged without listing it
    std::optional<SCAN::FolderRecord> UnchangedRecord(const std::string& folder);
    /*! \brief Whether a folder's record shows it unchanged, by its time or else by its listing
     \param listing [out] the listing, where the folder had to be listed
     */
    bool FolderUnchanged(const std::string& folder,
                         std::shared_ptr<const SCAN::CDirectorySnapshot>& listing);

    /*! \brief Whether a folder holds .nomedia, from its record where it is unchanged
     \param list whether to list the folder, which a scan is about to, rather than look into it
     */
    bool FolderHasNoMedia(const std::string& folder, bool list = false);

    /*! \brief Whether anything in a folder, or in a folder below it, has changed since their records
     were stored. Only the folders with folders of their own to look into are listed.
     */
    bool FolderChanged(const std::string& folder, bool tvShow = false);

    //! \brief The records of an extras folder and of the folders below it
    SCAN::FolderRecords ListFolderRecords(const std::string& folder);
    /*!
     \brief Store the records of folders in one transaction, unless one is open. Where it fails,
     none is stored, and the next scan lists the folders again.
     */
    void StoreRecords(const SCAN::FolderRecords& records);
    /*! \brief Add the extras of an extras folder to the one movie of \p parent, and record its
     folders once all of them could be listed, as they were listed before its extras were read, so
     that their records show nothing added since
     \param contentChanges the content changes counted as \p parent was listed, for the records
     \return false where \p parent holds no single movie, or no movies any more, or where \p folder
     has content set on it, which is left to its own scan
     */
    bool AddExtrasFolder(const std::string& parent,
                         const std::string& folder,
                         unsigned int contentChanges);

    /*! \brief Add the extras folders beside a movie's disc that have changed since they were added
     \param discFolder the listing of the folder holding the disc structure
     \return whether an extras folder was added again, so may have lost an extra
     */
    bool AddExtrasBesideDisc(const SCAN::CDirectorySnapshot& discFolder,
                             unsigned int contentChanges);

    /*! \brief The files of a show that has changed, from a listing of each of its folders, and the
     records of those folders
     \param ahead whether it is listed ahead of its turn, which is given up once the scan is stopped
     \return false where a folder of it couldn't be listed
     */
    bool CollectShowFiles(const std::string& folder,
                          CFileItemList& files,
                          SCAN::FolderRecords& records,
                          bool recorded = true,
                          bool ahead = false);

    void StoreShowRecords(const std::string& show);

    //! \brief Forget the listings of a folder and of those below it, once the scan has left them
    void ForgetListings(const std::string& folder);
    //! \brief Forget what the look-ups listed of a folder and of those below it, once all are done
    void ForgetLookUps(const std::string& folder);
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
     * \return InfoRet::INFO_ERROR on failure, InfoRet::ADDED if movie added, InfoRet::HAVE_ALREADY if versions added
     */
    InfoRet AddBlurayPlaylistVersions(const CFileItemList& blurayItems,
                                      const ADDON::ScraperPtr& scraper,
                                      bool bDirNames,
                                      bool useLocal);

    std::pair<InfoType, std::unique_ptr<IVideoInfoTagLoader>> ReadInfoTag(
        CFileItem& item, const ADDON::ScraperPtr& scraper, bool lookInFolder, bool resetTag) const;

    //! Sticky - never reset, so a scanner instance is good for one scan only
    std::atomic<bool> m_bStop{false};
    bool m_scanAll;
    bool m_scanSubtree{false};

    //! Lookups so far that failed, rather than finding nothing. A directory in which one failed
    //! isn't recorded, so that the next scan tries it again.
    unsigned int m_failedLookups{0};
    //! The archives (eg. rar://) the scan couldn't list
    unsigned int m_unlistedArchives{0};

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

    //! \brief Count a video written, once committed, and announce it
    void Added(ScanSummary::Item item, const CFileItem& video);

    /*! \brief What a scan does with one kind of video among a folder's items: whether an item is
     looked up ahead and how, and how it is added in its turn. It keeps nothing of a folder, which
     the folder's ItemLookups hold. PlanLookups() and ReadDiscsAhead() call the handler of the
     folder's content; PlanLookups(), LookUpItem() and HandBackItem() that of each item's kind, its
     scraper's content; and EndLookups() every handler, whatever the folder's content.
     */
    class IScanHandler
    {
    public:
      virtual ~IScanHandler() = default;

      //! What an item of the kind counts as in the summary
      virtual ScanSummary::Type SummaryType() const = 0;
      //! The expressions of the items left out of a folder of the kind: <excludetvshowsfromscan> in
      //! advancedsettings.xml for shows, <excludefromscan> for the others
      virtual const std::vector<std::string>& ExcludeFromScan() const = 0;
      //! Scan thread, before any item of a folder of the kind is looked up
      virtual void PlanFolder(ItemLookups& batch) {}
      //! Scan thread: whether an item is looked up ahead, on a look-up thread. Neither one a dialog
      //! shows nor a refresh's first item, given a url, is asked about.
      virtual bool LooksUpAhead(const ItemLookups& batch, const CFileItem& item) const
      {
        return false;
      }
      //! The look-up of an item looked up ahead, of the kind's own type (MovieLookup, ShowLookup)
      virtual std::unique_ptr<VideoLookup> NewLookup() const { return nullptr; }
      //! Scan thread, once a folder of the kind is planned: what is read ahead of its look-ups
      virtual void ReadAhead(const ItemLookups& batch) {}
      //! Any thread: look item \p i up ahead, into \p lookup, which NewLookup() made. Never writes,
      //! never shows a dialog. \return false where it is left to be looked up in its turn
      virtual bool LookUp(const ItemLookups& batch, size_t i, VideoLookup& lookup) const
      {
        return false;
      }
      /*! \brief Scan thread, in the order of the items: add item \p i
       \param lookup what looking it up ahead found, or nullptr where it is looked up now
       \param settle called once with what adding it gave: it counts the item, and returns false
       where the scan stops. Only a movie's disc extras are added after it; a show's episodes, and
       the versions and extras a movie's nfo records, are added before it.
       \return false to look up no more, as settle returned
       */
      virtual bool HandBack(ItemLookups& batch,
                            size_t i,
                            VideoLookup* lookup,
                            const std::function<bool(InfoRet)>& settle) = 0;
      //! Whether the progress moves with each item of a folder, rather than with each show finished
      virtual bool ReportsProgressByItem() const { return true; }
      //! What an item of the kind the library had already counts as in the summary
      virtual ScanSummary::Type ExistingType(const CFileItem& item) const { return SummaryType(); }
      //! Scan thread, once a folder's items are added, whatever the folder's content
      virtual void EndFolder(ItemLookups& batch) {}
    };

    /*! \brief How a scan prepares and writes one kind of video: what it reads of the file system
     besides what every video has read, and its rows in the library. PrepareVideo() and WriteVideo()
     call the writer of the video's kind, and keep what every kind shares.
     */
    class IVideoWriter
    {
    public:
      virtual ~IVideoWriter() = default;

      //! Whether it writes \p item, among the videos of its content
      virtual bool Writes(const CFileItem& item) const { return true; }
      //! Any thread: read the playlist a bluray:// path names, and the streams it holds
      virtual bool ReadPlaylist(CFileItem& item) const;
      /*! \brief Any thread, once the video's art, streams and geometry are read: what else its kind
       reads of the file system. Never writes.
       \param path the video's path, as its playlist gave it
       */
      virtual void Prepare(CFileItem& item,
                           const std::string& path,
                           bool videoFolder,
                           bool useLocal,
                           bool libraryImport,
                           PreparedVideo& video,
                           KODI::REGEXP::RegExpCache& regexps) const
      {
      }
      //! Scan thread, before the video is written: the title it is counted by once added
      virtual std::string AddedTitle(const CVideoInfoTag& details,
                                     const CVideoInfoTag* showInfo) const
      {
        return details.m_strTitle;
      }
      /*! \brief Scan thread, in the transaction WriteVideo() holds: write the video's rows
       \param showInfo the show of an episode
       \return the video's id, or -1 where it wasn't written
       */
      virtual long Write(CFileItem& item,
                         const PreparedVideo& video,
                         const CVideoInfoTag* showInfo,
                         bool libraryImport) = 0;
      //! What the video counts as in the summary once added
      virtual ScanSummary::Type AddedType(const CVideoInfoTag* showInfo) const = 0;
    };
    class CMovieScanHandler;
    class CMovieVersionScanHandler;
    class CTvWriter;
    class CTvShowScanHandler;
    class CEpisodeScanHandler;
    class CMusicVideoScanHandler;

    //! \brief The handler of the items of \p content, nullptr where the content has none
    IScanHandler* Handler(ADDON::ContentType content) const;
    //! \brief The writer of a video of \p content, the one registered for the content that writes
    //! \p item, nullptr where there is none
    IVideoWriter* Writer(ADDON::ContentType content, const CFileItem& item) const;

    //! The handlers, one of each kind, which the constructor makes and registers
    struct ScanHandlers;
    std::unique_ptr<ScanHandlers> m_scanHandlers;
    //! The handler of the items of each content \sa Handler()
    std::unordered_map<ADDON::ContentType, IScanHandler*> m_handlersByContent;
    //! The writers of the videos of each content: the handlers of a folder's items, and the kinds
    //! only written, a movie's versions and a show's episodes \sa Writer()
    std::unordered_multimap<ADDON::ContentType, IVideoWriter*> m_writersByContent;

    //! The most items a batch writes in one transaction, and the longest it writes for
    SCAN::CScanWriteBatch::Limit m_batchLimit;
    //! Whether a batch is committed before the scan waits for the next video. Tests keep it open, to
    //! know what it holds.
    bool m_commitBeforeWaiting{true};
    //! The most folders whose movies are looked up together (FOLDERS_LOOKED_UP_TOGETHER), which
    //! tests lower
    size_t m_foldersLookedUpTogether;
    //! The transactions batches were committed in, or failed to be
    unsigned int m_batchTransactions{0};

    SimilarVideoScanAction m_similarVideoAction{SimilarVideoScanAction::NONE};
    bool m_ignoreVideoExtras{false};
    //! Whether hidden files are shown, which a scan reads once
    bool m_showHidden{false};

    //! Whether RetrieveVideoInfo() leaves a movie's extras to AddMovieExtras()
    bool m_deferMovieExtras{false};

    //! The movie given to RefreshInPlace()
    int m_movieInPlace{-1};

    //! The ids RetrieveVideoInfo() looks movies and tv shows up by, where it would otherwise search
    ADDON::CScraper::UniqueIDs m_uniqueIDs;

    //! Whether the folder a movie is in names it (the scraper's "movies are in separate folders")
    bool m_useFolderNames{false};

    CVideoDatabase m_database;
    std::set<int> m_pathsToClean;
    std::shared_ptr<CAdvancedSettings> m_advancedSettings;
    CVideoDatabase::ScraperCache m_scraperCache;

    //! The artwork side of the scan
    CVideoInfoScannerArt m_art;
    //! The streams side of the scan
    CVideoInfoScannerStreams m_streams;
    CVideoInfoScannerExtras m_extras{m_database, m_art, &m_streams};

    //! \brief Tells the scan's statistics of a call made at its scraper gate, and logs a slow one
    static void ScraperCallMade(ADDON::CScraperCalls::Clock::duration call,
                                ADDON::CScraperCalls::Clock::duration waited);

    /*!
     \brief The gate the scan's calls to its scrapers go through, put on each of the scan's threads:
     the call for the video being added goes first, then those of the videos looked up ahead of it,
     in the order the scan adds them (see SCAN::CScanLookups::CPlace). Stop() lets those waiting through.
     */
    mutable ADDON::CScraperCalls m_scraperCalls{&SCAN::CScanLookups::Place, &ScraperCallMade};
    //! Where the scan's time and memory went, for its summary
    SCAN::CScanStats m_stats;

    //! The progress of the whole scan, by folder
    SCAN::CScanProgress m_progress;
    //! The shows of a source counted as found, finished once their episodes are added
    std::set<std::string, std::less<>> m_progressShows;

    CScanPathTable m_pathTable{m_database};
    //! Listings taken of folders the scan has yet to leave
    std::unordered_map<std::string, std::shared_ptr<const SCAN::CDirectorySnapshot>> m_snapshots;
    //! The order the listings were taken in, the oldest let go of first
    std::deque<std::string> m_snapshotOrder;
    //! Held over the listings taken, which a look-up reads on its own thread \sa TakenSnapshot()
    mutable std::mutex m_snapshotsLock;
    //! The modified time of each folder, read before its listing
    std::map<std::string, std::optional<int64_t>, std::less<>> m_listedTimes;
    //! Held over the times, as a show looked up ahead is listed on a look-up's thread
    std::mutex m_listedTimesLock;
    //! The file probed last, and its own streams, which its other episodes have too
    std::optional<std::pair<std::string, CStreamDetails>> m_lastProbed;
    //! The folders the scan has listed itself, whose listings the directory cache holds as they were
    //! then, so that a video's subtitles are looked for in them \sa ListedFolder()
    std::set<std::string, std::less<>> m_listedFolders;
    mutable std::mutex m_listedFoldersLock;

    //! \brief The listing the scan took of a folder, where it still holds it, else nullptr; asked
    //! from any thread
    std::shared_ptr<const SCAN::CDirectorySnapshot> TakenSnapshot(const std::string& folder) const
    {
      std::unique_lock lock(m_snapshotsLock);
      const auto taken{m_snapshots.find(folder)};
      return taken != m_snapshots.end() ? taken->second : nullptr;
    }

    //! Whether the scan has listed \p folder itself, asked from any thread
    bool ListedFolder(const std::string& folder) const
    {
      std::unique_lock lock(m_listedFoldersLock);
      return m_listedFolders.contains(folder);
    }

    mutable CFolderListings m_subtitleFolders;

    //! The movies of the folder whose items are being added
    const CVideoDatabase::FolderMovies* m_folderMovies{nullptr};
    //! The item being added, as the order the shows' details are read in has it
    ADDON::CShowOrder::CAdding* m_adding{nullptr};
    std::unordered_map<std::string, FolderSettingsDigests> m_folderSettings;
    //! The records of the folders of each show, stored once its episodes are added
    std::unordered_map<std::string, SCAN::FolderRecords> m_showRecords;

  private:
    /*!
     * \brief Count an item that wasn't added in the summary, and log it as an event
     * \param[in] type What the item is
     * \param[in] path Path of the item
     * \param[in] failed Whether its lookup failed, rather than found nothing
     */
    void NotAdded(ScanSummary::Type type, const std::string& path, bool failed);
    /*!
     \brief Log what the scan added and didn't, and where its time and memory went
     \param took how long the scan took
     */
    void ReportSummary(std::chrono::steady_clock::duration took);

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

    //! \brief Read the editions known to the library, once
    void LoadVideoVersionTypes();

    /*!
     * \brief Look for the name of an edition known to the library (ex. "Director's Cut") within the
     *        name of the folder holding a disc, once the editions have been read. The longest match
     *        wins, and a match at the very start of the folder name is ignored as that is a movie
     *        whose title is an edition name (ex. "The Final Cut (2004)") rather than a version of
     *        another movie.
     * \param[in] folderName Name of the folder holding the disc
     * \return The edition's name as held in the library, empty if none was recognised
     */
    std::string FindEditionInFolderName(const std::string& folderName) const;

    mutable KODI::REGEXP::RegExpCache m_regexpCache;

    //! Editions known to the library, cached for the duration of a scan
    std::vector<std::string> m_videoVersionTypes;
    bool m_videoVersionTypesCached{false};

    //! Last, so that its threads are joined before the members they use go. Mutable, as a look-up
    //! drops a disc the scan turns out not to need.
    mutable SCAN::CScanReadAhead m_discReadAhead{2 * DiscReaders(), DiscReaders(),
                                                 &DiscReaderScope};
  };
  } // namespace KODI::VIDEO
