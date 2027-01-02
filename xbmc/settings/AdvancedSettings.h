/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "media/MediaSection.h"
#include "pictures/PictureScalingAlgorithm.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/ISettingsHandler.h"
#include "threads/CriticalSection.h"
#include "utils/RegExp.h"
#include "utils/SortUtils.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

class CProfileManager;
class CSettings;
class CSettingsManager;
class CVariant;
struct IntegerSettingOption;

class TiXmlElement;
namespace ADDON
{
  class IAddon;
}

class DatabaseSettings
{
public:
  static constexpr unsigned int DEFAULT_CONNECT_TIMEOUT = 5; // secs

  DatabaseSettings() { Reset(); }
  void Reset()
  {
    type.clear();
    host.clear();
    port.clear();
    user.clear();
    pass.clear();
    name.clear();
    key.clear();
    cert.clear();
    ca.clear();
    capath.clear();
    ciphers.clear();
    connecttimeout = DEFAULT_CONNECT_TIMEOUT;
    compression = false;
  };
  std::string type;
  std::string host;
  std::string port;
  std::string user;
  std::string pass;
  std::string name;
  std::string key;
  std::string cert;
  std::string ca;
  std::string capath;
  std::string ciphers;
  unsigned int connecttimeout{DEFAULT_CONNECT_TIMEOUT};
  bool compression;
};

struct TVShowRegexp
{
  bool byDate;
  bool byTitle;
  std::string regexp;
  int defaultSeason;

  TVShowRegexp(bool d, const std::string& r, int s = 1, bool t = false)
    : byDate(d), byTitle(t), regexp(r), defaultSeason(s)
  {
  }
};

struct RefreshOverride
{
  float fpsmin;
  float fpsmax;

  float refreshmin;
  float refreshmax;

  bool  fallback;
};


struct RefreshVideoLatency
{
  float refreshmin;
  float refreshmax;

  float delay;
  float hdrextradelay;
};

using SETTINGS_TVSHOWLIST = std::vector<TVShowRegexp>;

using AdvancedSettingsCallback = std::function<void()>;

class CAdvancedSettings : public ISettingCallback, public ISettingsHandler
{
  public:
    CAdvancedSettings() = default;

    void OnSettingsLoaded() override;
    void OnSettingsUnloaded() override;

    void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

    void Initialize(CSettingsManager& settingsMgr);
    void Uninitialize(CSettingsManager& settingsMgr);
    bool Initialized() const { return m_initialized; }
    void AddSettingsFile(const std::string &filename);
    bool Load(const CProfileManager &profileManager);

    /*!
     * \brief Register a callback to receive notifications when the advanced settings are loaded.
     * 
     * \param[in] callback
     * \return opaque callback handle
     * 
     * \note The callback functions are invoked on the thread that loads the settings.
     *       Callbacks should perform only fast non-blocking work to avoid holding up the execution
     *       of other callbacks.
     *       A callback must not acquire locks that may be held while registering or unregistering.
     */
    int RegisterSettingsLoadedCallback(AdvancedSettingsCallback callback);

    /*!
     * \brief Unregister a callback for notifications of advanced settings load.
     *        Note: unregistering a callback from callback context is not allowed and will cause
     *              problems.
     * \param[in] handle callback handle
     */
    void UnregisterSettingsLoadedCallback(int handle);

    static void GetCustomTVRegexps(const TiXmlElement* pRootElement, SETTINGS_TVSHOWLIST& settings);
    static void GetCustomRegexps(const TiXmlElement* pRootElement,
                                 std::vector<std::string>& settings);
    static void GetCustomExtensions(const TiXmlElement* pRootElement, std::string& extensions);

    std::string m_audioDefaultPlayer;
    float m_audioPlayCountMinimumPercent;
    float m_limiterHold;
    float m_limiterRelease;

    bool  m_omlSync = true;

    float m_videoSubsDelayRange;
    float m_videoSubsDelayStep;
    float m_videoAudioDelayRange;
    float m_videoAudioDelayStep;
    bool m_videoUseTimeSeeking;
    bool m_videoSmoothPercentToTimeSeeking;
    int m_videoTimeSeekForward;
    int m_videoTimeSeekBackward;
    int m_videoTimeSeekForwardBig;
    int m_videoTimeSeekBackwardBig;
    int m_videoPercentSeekForward;
    int m_videoPercentSeekBackward;
    int m_videoPercentSeekForwardBig;
    int m_videoPercentSeekBackwardBig;
    std::vector<int> m_seekSteps;
    std::string m_videoPPFFmpegPostProc;
    bool m_videoVDPAUtelecine;
    bool m_videoVDPAUdeintSkipChromaHD;
    bool m_musicUseTimeSeeking;
    int m_musicTimeSeekForward;
    int m_musicTimeSeekBackward;
    int m_musicTimeSeekForwardBig;
    int m_musicTimeSeekBackwardBig;
    int m_musicPercentSeekForward;
    int m_musicPercentSeekBackward;
    int m_musicPercentSeekForwardBig;
    int m_musicPercentSeekBackwardBig;
    int m_videoIgnoreSecondsAtStart;
    float m_videoIgnorePercentAtEnd;

    //! \brief Share of a title's samples a second shape needs before content counts as varying.
    float m_videoContentGeometryVariesShare;
    float m_audioApplyDrc;
    unsigned int m_maxPassthroughOffSyncDuration = 50; // when 50 ms off adjust
    bool m_AllowMultiChannelFloat = false; // Android only switch to be removed in v22
    bool m_superviseAudioDelay = false; // Android only to correct broken audio firmwares
    int m_recoveryTime = 0; // Time to recover the sink. Default: disabled 0 ms

    int   m_videoVDPAUScaling;
    float m_videoNonLinStretchRatio;
    float m_videoAutoScaleMaxFps;
    std::vector<RefreshOverride> m_videoAdjustRefreshOverrides;
    std::vector<RefreshVideoLatency> m_videoRefreshLatency;
    bool m_videoDebugThreads;
    int m_videoDebugThreadsCount;
    bool m_videoDebugThreadsCores;
    int m_videoDebugThreadsGraph; //!< 0 off, 1 bars, 2 history
    bool m_videoDebugCpuGraphMemory;
    bool m_videoDebugSystem;
    bool m_videoDebugFrames;
    bool m_videoDebugSystemGraph;
    bool m_videoDebugSyncGraph;
    bool m_videoDebugNetworkGraph;
    bool m_videoDebugBufferGraph;
    bool m_videoDebugPictureGraph;
    bool m_videoDebugThreadGraph;
    bool m_videoDebugAlarm; //!< show nothing but the lines about playback problems
    //! Player Debug Info lines to show, one bit per line, numbered by the option values of
    //! playerdebug.lines in settings.xml
    unsigned int m_videoDebugLines;
    int m_videoDebugTextSize; //!< in %
    int m_videoDebugTextBackdrop; //!< opacity in %, 0 for none
    int m_videoDebugTextPosition; //!< 0 top left, 1 top right, 2 bottom left, 3 bottom right
    //! Lines shown at the other edge than the text position, on the same side, one bit per line
    unsigned int m_videoDebugBottomLines;
    bool m_videoDebugHighlight;
    bool m_videoDebugHideLines; //!< the lines whose values a graphic shows
    bool m_videoDebugVerdictProblems; //!< show the verdict only while there is a problem
    int m_videoDebugGraphicsPosition; //!< as m_videoDebugTextPosition
    int m_videoDebugGraphicsSize; //!< in %
    int m_videoDebugGraphicsPixels; //!< of the screen, per second
    int m_videoDebugGraphicsMinutes;
    float m_videoDefaultLatency;
    float m_videoDefaultHdrExtraLatency;
    bool m_DXVACheckCompatibility;
    bool m_DXVACheckCompatibilityPresent;
    int  m_videoFpsDetect;
    // Read by the decoder threads during playback
    std::atomic<bool> m_videoDebugGraph;
    bool m_videoDebugGraphLogScale;
    bool m_videoDebugGraphSweep;
    std::atomic<bool> m_videoDebugGraphFrameTypes;
    int m_videoDebugGraphHeight; //!< percent of the screen height, 0 to fill the space below the text
    std::atomic<int> m_videoDebugGraphAudio; //!< 0 off, 1 overlay, 2 band
    //! Record every frame to a file while the player debug overlay is shown
    bool m_videoDebugRecord;
    float m_gamesPacingMarginMs;
    float m_minTempo;
    float m_maxTempo;
    bool m_videoPreferStereoStream = false;

    std::string m_videoDefaultPlayer;
    float m_videoPlayCountMinimumPercent;
    bool m_videoBypassCodecProfile = false; // Android only to bypass reported codec capabilities

    float m_slideshowBlackBarCompensation;
    float m_slideshowZoomAmount;
    float m_slideshowPanAmount;

    int m_songInfoDuration;
    int m_logLevel;
    int m_logLevelHint;
    std::string m_cddbAddress;
    bool m_addSourceOnTop; //!< True to put 'add source' buttons on top

    //airtunes + airplay
    int m_airTunesPort;
    int m_airPlayPort;

    /*! \brief Only used in linux for the udisks and udisks2 providers
    * defines if kodi should automount media drives
    * @note if kodi is running standalone (--standalone option) it will
    * be set to tue
    */
    bool m_handleMounting;
    /*! \brief Only used in linux for the udisks and udisks2 providers
    * defines if kodi should automount optical discs
    */
    bool m_autoMountOpticalMedia{true};

    bool m_fullScreenOnMovieStart;
    std::string m_videoCleanDateTimeRegExp;
    std::string m_videoFilenameAttributePairsRegExp;
    std::vector<std::string> m_videoCleanStringRegExps;
    //! \brief The patterns a listing of \p section leaves out: none for a section without its
    //! own.
    const std::vector<std::string>& GetExcludeFromListingRegExps(
        KODI::MEDIA::MediaSection section) const;
    std::vector<std::string> m_videoExcludeFromListingRegExps;
    std::vector<std::string> m_allExcludeFromScanRegExps;
    std::vector<std::string> m_moviesExcludeFromScanRegExps;
    std::vector<std::string> m_tvshowExcludeFromScanRegExps;
    std::vector<std::string> m_audioExcludeFromListingRegExps;
    std::vector<std::string> m_audioExcludeFromScanRegExps;
    std::vector<std::string> m_pictureExcludeFromListingRegExps;
    std::vector<CRegExp> m_videoStackRegExps;
    std::vector<CRegExp> m_folderStackRegExps;
    std::vector<std::string> m_trailerMatchRegExps;
    std::string m_titleTrailingPartNumberRegExp;
    std::string m_trailingPartNumberRegExp;
    SETTINGS_TVSHOWLIST m_tvshowEnumRegExps;
    std::string m_tvshowMultiPartEnumRegExp;
    using StringMapping = std::vector<std::pair<std::string, std::string>>;
    StringMapping m_pathSubstitutions;
    int m_remoteDelay; ///< \brief number of remote messages to ignore before repeating
    bool m_bScanIRServer;

    bool m_playlistAsFolders;
    bool m_detectAsUdf;

    unsigned int m_fanartRes; ///< \brief the maximal resolution to cache fanart at (assumes 16x9)
    unsigned int m_imageRes;  ///< \brief the maximal resolution to cache images at (assumes 16x9)
    CPictureScalingAlgorithm::Algorithm m_imageScalingAlgorithm;
    unsigned int
        m_imageQualityJpeg; ///< \brief the stored jpeg quality the lower the better (default: 4)

    int m_sambaclienttimeout;
    std::string m_sambadoscodepage;
    bool m_sambastatfiles;

    bool m_bHTTPDirectoryStatFilesize;

    bool m_bFTPThumbs;
    bool m_bShoutcastArt;

    std::string m_musicThumbs;

    int m_iMusicLibraryRecentlyAddedItems;
    int m_iMusicLibraryDateAdded;
    bool m_bMusicLibraryAllItemsOnBottom;
    bool m_bMusicLibraryCleanOnUpdate;
    bool m_bMusicLibraryArtistSortOnUpdate;
    bool m_bMusicLibraryUseISODates;
    bool m_bMusicLibraryArtistNavigatesToSongs;
    std::string m_strMusicLibraryAlbumFormat;
    bool m_prioritiseAPEv2tags;
    std::string m_musicItemSeparator;
    std::vector<std::string> m_musicArtistSeparators;
    std::string m_videoItemSeparator;
    std::vector<std::string> m_musicTagsFromFileFilters;

    bool m_bVideoLibraryAllItemsOnBottom;
    int m_iVideoLibraryRecentlyAddedItems;
    bool m_bVideoLibraryCleanOnUpdate;
    bool m_bVideoLibraryUseFastHash;
    bool m_bVideoLibraryImportWatchedState{true};
    bool m_bVideoLibraryImportResumePoint{true};

    bool m_bVideoScannerIgnoreErrors;
    int m_iVideoLibraryDateAdded;
    std::unordered_set<std::string> m_videoScannerMetadataSources;

    bool m_caseSensitiveLocalArtMatch{true};
    int m_minimumEpisodePlaylistDuration; // seconds
    bool m_disableEpisodeRanges{false};
    bool m_parseBlurayProjectFile{true};
    bool m_bNoRemoteArtWithLocalScraper{false};
    bool m_ignoreFolderNamesInArchives{true};

    int m_iEpgUpdateCheckInterval;  // seconds
    int m_iEpgCleanupInterval;      // seconds
    int m_iEpgActiveTagCheckInterval; // seconds
    int m_iEpgRetryInterruptedUpdateInterval; // seconds
    int m_iEpgUpdateEmptyTagsInterval; // seconds
    bool m_bEpgDisplayUpdatePopup;
    bool m_bEpgDisplayIncrementalUpdatePopup;

    // EDL Commercial Break
    bool m_bEdlMergeShortCommBreaks;
    /*!< @brief If GUI notifications should be shown when reaching the start of commercial breaks */
    bool m_EdlDisplayCommbreakNotifications;
    int m_iEdlMaxCommBreakLength;   // seconds
    int m_iEdlMinCommBreakLength;   // seconds
    int m_iEdlMaxCommBreakGap;      // seconds
    int m_iEdlMaxStartGap;          // seconds
    int m_iEdlCommBreakAutowait;    // seconds
    int m_iEdlCommBreakAutowind;    // seconds

    int m_curlconnecttimeout;
    int m_curllowspeedtime;
    int m_curlretries;
    int m_curlKeepAliveInterval;    // seconds
    bool m_curlDisableIPV6;
    bool m_curlDisableHTTP2;

    std::string m_caTrustFile;

    bool m_minimizeToTray; /* win32 only */
    bool m_fullScreen{false};
    bool m_startFullScreen;
    bool m_showExitButton; /* Ideal for appliances to hide a 'useless' button */
    bool m_canWindowed;
    bool m_splashImage;
    bool m_alwaysOnTop;  /* makes xbmc to run always on top .. osx/win32 only .. */
    int m_playlistRetries;
    int m_playlistTimeout;
    bool m_GLRectangleHack;
    int m_iSkipLoopFilter;

    bool m_bVirtualShares;

    std::string m_cpuTempCmd;
    std::string m_gpuTempCmd;

    /* Power management command overrides */
    std::string m_powerdownCommand;
    std::string m_rebootCommand;
    std::string m_suspendCommand;
    std::string m_hibernateCommand;

    /* PVR/TV related advanced settings */
    int m_iPVRTimeCorrection;     /*!< @brief correct all times (epg tags, timer tags, recording tags) by this amount of minutes. defaults to 0. */
    int m_iPVRInfoToggleInterval; /*!< @brief if there are more than 1 pvr gui info item available (e.g. multiple recordings active at the same time), use this toggle delay in milliseconds. defaults to 3000. */
    bool m_bPVRChannelIconsAutoScan; /*!< @brief automatically scan user defined folder for channel icons when loading internal channel groups */
    bool m_bPVRAutoScanIconsUserSet; /*!< @brief mark channel icons populated by auto scan as "user set" */
    uint32_t
        m_iPVRNumericChannelSwitchTimeout; /*!< @brief time in msecs after that a channel switch occurs after entering a channel number, if confirmchannelswitch is disabled */
    int m_iPVRTimeshiftThreshold; /*!< @brief time diff between current playing time and timeshift buffer end, in seconds, before a playing stream is displayed as timeshifting. */
    bool m_bPVRTimeshiftSimpleOSD; /*!< @brief use simple timeshift OSD (with progress only for the playing event instead of progress for the whole ts buffer). */
    SortDescription m_PVRDefaultSortOrder; /*!< @brief SortDecription used to store default recording sort type and sort order */

    DatabaseSettings m_databaseMusic; // advanced music database setup
    DatabaseSettings m_databaseVideo; // advanced video database setup
    DatabaseSettings m_databaseTV;    // advanced tv database setup
    DatabaseSettings m_databaseEpg;   /*!< advanced EPG database setup */

    bool m_useLocaleCollation;

    bool m_guiVisualizeDirtyRegions;
    int  m_guiAlgorithmDirtyRegions;
    bool m_guiSmartRedraw;
    int32_t m_guiAnisotropicFiltering{0};
    bool m_guiFrontToBackRendering{false};
    bool m_guiGeometryClear{true};
    bool m_guiAsyncTextureUpload{false};
    bool m_guiVideoLayoutTransparent{false};

    unsigned int m_addonPackageFolderSize;

    bool m_jsonOutputCompact;
    unsigned int m_jsonTcpPort;

    bool m_enableMultimediaKeys;
    std::vector<std::string> m_settingsFiles;
    void ParseSettingsFile(const std::string &file);

    float GetLatencyTweak(float refreshrate, bool isHDREnabled) const;
    bool m_initialized{false};

    void SetDebugMode(bool debug);

    //! \brief Toggles dirty-region visualization
    void ToggleDirtyRegionVisualization()
    {
      m_guiVisualizeDirtyRegions = !m_guiVisualizeDirtyRegions;
    }

    // runtime settings which cannot be set from advancedsettings.xml
    std::string m_videoExtensions;
    std::string m_archiveExtensions;
    std::string m_compoundArchiveExtensions;
    std::string m_discStubExtensions;
    std::string m_subtitlesExtensions;
    std::string m_musicExtensions;
    std::string m_pictureExtensions;

    std::string m_stereoscopicregex_3d;
    std::string m_stereoscopicregex_sbs;
    std::string m_stereoscopicregex_tab;

    bool m_openGlDebugging;

    std::string m_userAgent;
    uint32_t m_nfsTimeout;
    int m_nfsRetries;
    uint32_t m_nfsMaxConnections; // per export
    uint32_t m_smbMaxConnections; // per server, where libsmbclient takes calls on several threads

  private:
    //! The Player Debug Info options from Settings > Services > Player debug
    void LoadPlayerDebugSettings(const CSettings& settings);
    //! Set the player debug settings of a preset, 0 is Custom and changes nothing
    void ApplyPlayerDebugPreset(int preset);
    void Initialize();
    void Clear();
    void SetExtraArtwork(const TiXmlElement* arttypes, std::vector<std::string>& artworkMap) const;

    std::vector<std::string> m_videoStackStrings;
    std::vector<std::string> m_folderStackStrings;

    mutable CCriticalSection m_listCritSection;
    std::map<int, AdvancedSettingsCallback> m_settingsLoadedCallbacks;
    std::string m_metadataSourcesPriv;
};
