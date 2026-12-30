/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AdvancedSettings.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "application/AppParams.h"
#include "filesystem/SpecialProtocol.h"
#include "language/Language.h"
#include "language/i18n/LanguageTable.h"
#include "messaging/helpers/AppThreadHelper.h"
#include "network/DNSNameCache.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "utils/FileUtils.h"
#include "utils/Set.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <climits>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

using namespace ADDON;

namespace
{
constexpr const char* SETTING_PLAYERDEBUG_LINES = "playerdebug.lines";
// While this thread applies a preset, the settings it changes are not changed by hand
thread_local bool applyingPlayerDebugPreset = false;

/*!
 * \brief Take the languages declared in a <languagecodes> block into the language table.
 * \param[in] element The block, or nullptr when the file has none.
 */
void LoadLanguageCodes(const TiXmlElement* element)
{
  if (element == nullptr)
    return;

  std::map<std::string, std::string> languages;
  for (const TiXmlElement* code = element->FirstChildElement("code"); code != nullptr;
       code = code->NextSiblingElement("code"))
  {
    const TiXmlNode* shortCode = code->FirstChildElement("short");
    const TiXmlNode* longName = code->FirstChildElement("long");

    if (shortCode != nullptr && shortCode->FirstChild() != nullptr && longName != nullptr &&
        longName->FirstChild() != nullptr)
    {
      languages.emplace(shortCode->FirstChild()->Value(), longName->FirstChild()->Value());
    }
    else
    {
      CLog::Log(LOGWARNING, "<languagecodes>: a <code> needs both <short> and <long>, ignored");
    }
  }

  KODI::LANGUAGE::I18N::CLanguageTable::GetInstance().Declare(languages);
}

/*!
 * \brief Take the words a <sorttokens> block asks a sort to step over.
 * \param[in] element The block, or nullptr when the file has none.
 * \param[out] tokens The words, each stored once per separator it may be followed by.
 */
void LoadSortTokens(const TiXmlNode* element, KODI::LANGUAGE::CLanguage::Tokens& tokens)
{
  if (element == nullptr || element->NoChildren())
    return;

  for (const TiXmlElement* token = element->FirstChildElement("token"); token != nullptr;
       token = token->NextSiblingElement())
  {
    if (token->FirstChild() == nullptr)
      continue;

    const char* separators = token->Attribute("separators");
    KODI::LANGUAGE::CLanguage::AddSortToken(
        tokens, token->FirstChild()->ValueStr(),
        separators != nullptr ? std::string_view{separators}
                              : KODI::LANGUAGE::CLanguage::DEFAULT_SORT_TOKEN_SEPARATORS);
  }
}

bool ValidateVideoStackRegex(const CRegExp& regex)
{
  if (regex.GetCaptureTotal() != 4)
  {
    CLog::Log(LOGERROR, "Invalid video stack RE ({}). Must have exactly 4 captures.",
              regex.GetPattern());
    return false;
  }
  return true;
};

void ParseDatabaseSettings(const TiXmlElement* element, DatabaseSettings& settings)
{
  XMLUtils::GetString(element, "type", settings.type);
  XMLUtils::GetString(element, "host", settings.host);
  XMLUtils::GetString(element, "port", settings.port);
  XMLUtils::GetString(element, "user", settings.user);
  XMLUtils::GetString(element, "pass", settings.pass);
  XMLUtils::GetString(element, "name", settings.name);
  XMLUtils::GetString(element, "key", settings.key);
  XMLUtils::GetString(element, "cert", settings.cert);
  XMLUtils::GetString(element, "ca", settings.ca);
  XMLUtils::GetString(element, "capath", settings.capath);
  XMLUtils::GetString(element, "ciphers", settings.ciphers);
  XMLUtils::GetUInt(element, "connecttimeout", settings.connecttimeout, 1, 300);
  XMLUtils::GetBoolean(element, "compression", settings.compression);
}
} // unnamed namespace

const std::vector<std::string>& CAdvancedSettings::GetExcludeFromListingRegExps(
    KODI::MEDIA::MediaSection section) const
{
  static const std::vector<std::string> none;
  switch (section)
  {
    case KODI::MEDIA::MediaSection::VIDEO:
      return m_videoExcludeFromListingRegExps;
    case KODI::MEDIA::MediaSection::MUSIC:
      return m_audioExcludeFromListingRegExps;
    case KODI::MEDIA::MediaSection::PICTURES:
      return m_pictureExcludeFromListingRegExps;
    case KODI::MEDIA::MediaSection::FILES:
    case KODI::MEDIA::MediaSection::PROGRAMS:
    case KODI::MEDIA::MediaSection::GAMES:
      break;
  }
  return none;
}

void CAdvancedSettings::OnSettingsLoaded()
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  // load advanced settings
  Load(*profileManager);

  // default players?
  CLog::Log(LOGINFO, "Default Video Player: {}", m_videoDefaultPlayer);
  CLog::Log(LOGINFO, "Default Audio Player: {}", m_audioDefaultPlayer);

  // setup any logging...
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (settings->GetBool(CSettings::SETTING_DEBUG_SHOWLOGINFO))
  {
    m_logLevel = std::max(m_logLevelHint, LOG_LEVEL_DEBUG_FREEMEM);
    CLog::Log(LOGINFO, "Enabled debug logging due to GUI setting ({})", m_logLevel);
  }
  else
  {
    m_logLevel = std::min(m_logLevelHint, LOG_LEVEL_DEBUG/*LOG_LEVEL_NORMAL*/);
    CLog::Log(LOGINFO, "Disabled debug logging due to GUI setting. Level {}.", m_logLevel);
  }
  CServiceBroker::GetLogging().SetLogLevel(m_logLevel);

  LoadPlayerDebugSettings(*settings);

  {
    std::lock_guard lock{m_listCritSection};
    for (const auto& [handle, callback] : m_settingsLoadedCallbacks)
      callback();
  }
}

void CAdvancedSettings::LoadPlayerDebugSettings(const CSettings& settings)
{
  // Assigned once complete, as the overlay reads them meanwhile
  const auto getLines = [&settings](const std::string& id)
  {
    unsigned int lines = 0;
    for (const CVariant& line : settings.GetList(id))
    {
      if (line.asInteger() >= 0 && line.asInteger() < 32)
        lines |= 1u << line.asInteger();
    }
    return lines;
  };
  m_videoDebugLines = getLines(SETTING_PLAYERDEBUG_LINES);

  m_videoDebugTextSize = settings.GetInt("playerdebug.textsize");
  m_videoDebugTextBackdrop = settings.GetInt("playerdebug.textbackdrop");
  m_videoDebugTextPosition = settings.GetInt("playerdebug.textposition");
  m_videoDebugHighlight = settings.GetBool("playerdebug.highlight");
  m_videoDebugHideLines = settings.GetBool("playerdebug.hidelines");
  m_videoDebugVerdictProblems = settings.GetBool("playerdebug.verdictproblems");
  m_videoDebugBottomLines = getLines("playerdebug.bottomlines");
  m_videoDebugGraphicsSize = settings.GetInt("playerdebug.graphicssize");
  m_videoDebugGraphicsPixels = settings.GetInt("playerdebug.graphicspixels");
  m_videoDebugGraphicsMinutes = settings.GetInt("playerdebug.graphicsminutes");
  m_videoDebugGraphicsPosition = settings.GetInt("playerdebug.graphicsposition");

  // These lines are only switched in the Lines setting. The bits are its option values.
  m_videoDebugThreads = (m_videoDebugLines & (1u << 7)) != 0;
  m_videoDebugThreadsCount = settings.GetInt("playerdebug.threadcount");
  m_videoDebugThreadsCores = (m_videoDebugLines & (1u << 4)) != 0;
  m_videoDebugThreadsGraph = settings.GetInt("playerdebug.cpugraph");
  m_videoDebugCpuGraphMemory = settings.GetBool("playerdebug.cpugraphmemory");

  m_videoDebugSystem = (m_videoDebugLines & (1u << 5)) != 0;
  m_videoDebugFrames = (m_videoDebugLines & (1u << 6)) != 0;
  m_videoDebugSystemGraph = settings.GetBool("playerdebug.frametimegraph");
  m_videoDebugSyncGraph = settings.GetBool("playerdebug.syncgraph");
  m_videoDebugNetworkGraph = settings.GetBool("playerdebug.networkgraph");
  m_videoDebugBufferGraph = settings.GetBool("playerdebug.buffergraph");
  m_videoDebugPictureGraph = settings.GetBool("playerdebug.picturegraph");
  m_videoDebugThreadGraph = settings.GetBool("playerdebug.threadgraph");
  m_videoDebugAlarm = settings.GetBool("playerdebug.alarm");

  m_videoDebugGraph = settings.GetBool("playerdebug.framesizegraph");
  m_videoDebugGraphLogScale = settings.GetInt("playerdebug.framesizescale") == 0;
  m_videoDebugGraphSweep = settings.GetInt("playerdebug.framesizemode") == 0;
  m_videoDebugGraphHeight = settings.GetInt("playerdebug.framesizeheight");
  m_videoDebugGraphFrameTypes = settings.GetBool("playerdebug.framesizetypes");
  m_videoDebugGraphAudio = settings.GetInt("playerdebug.framesizeaudio");

  m_videoDebugRecord = settings.GetBool("playerdebug.record");
}

void CAdvancedSettings::OnSettingsUnloaded()
{
  m_initialized = false;
}

void CAdvancedSettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  const std::string &settingId = setting->GetId();
  if (settingId == CSettings::SETTING_DEBUG_SHOWLOGINFO)
    SetDebugMode(std::static_pointer_cast<const CSettingBool>(setting)->GetValue());
  else if (settingId == "playerdebug.preset")
    ApplyPlayerDebugPreset(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
  else if (StringUtils::StartsWith(settingId, "playerdebug."))
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    LoadPlayerDebugSettings(*settings);
    // A setting of the preset changed by hand no longer matches it
    if (!applyingPlayerDebugPreset &&
        (settingId == SETTING_PLAYERDEBUG_LINES || settingId == "playerdebug.cpugraph" ||
         settingId == "playerdebug.frametimegraph" || settingId == "playerdebug.syncgraph" ||
         settingId == "playerdebug.networkgraph" || settingId == "playerdebug.buffergraph" ||
         settingId == "playerdebug.picturegraph" || settingId == "playerdebug.threadgraph" ||
         settingId == "playerdebug.framesizegraph" || settingId == "playerdebug.framesizetypes"))
    {
      // Not from here, as this setting is locked until its callbacks return. Applying a preset
      // locks the same settings the other way round, so both at once would wait for each other.
      KODI::MESSAGING::HELPERS::PostToAppThread([settings]
                                                { settings->SetInt("playerdebug.preset", 0); });
    }
  }
}

void CAdvancedSettings::ApplyPlayerDebugPreset(int preset)
{
  // What a preset sets: the lines, the CPU graphic (0 off, 2 history), the frame time graphic, and
  // the frame size graph with its frame types. The layout, the graph's look and the recording are
  // left as they are.
  struct Preset
  {
    std::vector<int> lines;
    int cpuGraph;
    bool frameTimeGraph;
    bool frameSizeGraph;
  };
  // Line options: 0 Audio, 1 Video, 2 Player, 3 Frame sizes, 4 Cores, 5 System, 6 Frames,
  // 7 Threads, 8 VSync, 9 Content geometry, 10 Overlay, 11 Background, 12 Renderer, 13 Cadence,
  // 14 Decoder, 15 HDR, 16 Network,
  // 17 Verdict, 18 Audio output
  static const std::array<Preset, 5> presets = {{
      {{0, 1, 2, 8}, 0, false, false}, // Basic
      {{17, 0, 1, 2, 16, 4, 5, 6, 13, 14, 10, 11, 7, 8}, 2, true, false}, // Performance
      {{17, 0, 1, 2, 16, 3, 6, 10, 8}, 0, false, true}, // Bitrate
      {{17, 0, 18, 1, 2, 16, 3, 4, 5, 6, 13, 14, 10, 11, 7, 8, 9, 15, 12},
       2,
       true,
       true}, // Everything
      {{17}, 0, false, false}, // Verdict
  }};
  if (preset < 1 || preset > static_cast<int>(presets.size()))
    return;

  const Preset& values = presets[preset - 1];
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  applyingPlayerDebugPreset = true;
  settings->SetList(SETTING_PLAYERDEBUG_LINES,
                    std::vector<CVariant>(values.lines.begin(), values.lines.end()));
  settings->SetInt("playerdebug.cpugraph", values.cpuGraph);
  settings->SetBool("playerdebug.frametimegraph", values.frameTimeGraph);
  // Go with the frame times, as other causes of stutter
  settings->SetBool("playerdebug.syncgraph", values.frameTimeGraph);
  settings->SetBool("playerdebug.networkgraph", values.frameTimeGraph);
  settings->SetBool("playerdebug.buffergraph", values.frameTimeGraph);
  settings->SetBool("playerdebug.picturegraph", values.frameTimeGraph);
  settings->SetBool("playerdebug.threadgraph", values.frameTimeGraph);
  settings->SetBool("playerdebug.framesizegraph", values.frameSizeGraph);
  if (values.frameSizeGraph)
    settings->SetBool("playerdebug.framesizetypes", true);
  applyingPlayerDebugPreset = false;
  LoadPlayerDebugSettings(*settings);
}

int CAdvancedSettings::RegisterSettingsLoadedCallback(AdvancedSettingsCallback callback)
{
  static std::atomic<int> nextHandle{0};
  std::lock_guard lock{m_listCritSection};
  const int handle{nextHandle++};
  m_settingsLoadedCallbacks.emplace(handle, std::move(callback));
  return handle;
}

void CAdvancedSettings::UnregisterSettingsLoadedCallback(int handle)
{
  std::lock_guard lock{m_listCritSection};
  m_settingsLoadedCallbacks.erase(handle);
}

void CAdvancedSettings::Initialize(CSettingsManager& settingsMgr)
{
  Initialize();

  const std::shared_ptr<const CAppParams> params = CServiceBroker::GetAppParams();

  if (params->GetLogLevel() == LOG_LEVEL_DEBUG)
  {
    m_logLevel = LOG_LEVEL_DEBUG;
    m_logLevelHint = LOG_LEVEL_DEBUG;
    CServiceBroker::GetLogging().SetLogLevel(LOG_LEVEL_DEBUG);
  }

  const std::string& settingsFile = params->GetSettingsFile();
  if (!settingsFile.empty())
    AddSettingsFile(settingsFile);

  if (params->IsStartFullScreen())
    m_startFullScreen = true;

  if (params->IsStandAlone())
    m_handleMounting = true;

  settingsMgr.RegisterSettingsHandler(this, true);
  settingsMgr.RegisterCallback(this, {CSettings::SETTING_DEBUG_SHOWLOGINFO,
                                      SETTING_PLAYERDEBUG_LINES,
                                      "playerdebug.textsize",
                                      "playerdebug.textbackdrop",
                                      "playerdebug.textposition",
                                      "playerdebug.bottomlines",
                                      "playerdebug.highlight",
                                      "playerdebug.hidelines",
                                      "playerdebug.verdictproblems",
                                      "playerdebug.graphicssize",
                                      "playerdebug.graphicspixels",
                                      "playerdebug.graphicsminutes",
                                      "playerdebug.graphicsposition",
                                      "playerdebug.preset",
                                      "playerdebug.threadcount",
                                      "playerdebug.cpugraph",
                                      "playerdebug.cpugraphmemory",
                                      "playerdebug.frametimegraph",
                                      "playerdebug.syncgraph",
                                      "playerdebug.networkgraph",
                                      "playerdebug.buffergraph",
                                      "playerdebug.picturegraph",
                                      "playerdebug.threadgraph",
                                      "playerdebug.alarm",
                                      "playerdebug.framesizegraph",
                                      "playerdebug.framesizescale",
                                      "playerdebug.framesizemode",
                                      "playerdebug.framesizeheight",
                                      "playerdebug.framesizetypes",
                                      "playerdebug.framesizeaudio",
                                      "playerdebug.record"});
}

void CAdvancedSettings::Uninitialize(CSettingsManager& settingsMgr)
{
  settingsMgr.UnregisterCallback(this);
  settingsMgr.UnregisterSettingsHandler(this);
  settingsMgr.UnregisterSettingOptionsFiller("loggingcomponents");

  Clear();

  m_initialized = false;
}

namespace
{
std::string EscapeSpecialChars(const std::string& str)
{
  static const std::regex specialChars{R"([-[\]{}()*+?.,\^$|#\s])"};
  return std::regex_replace(str, specialChars, R"(\$&)");
}
} // namespace

void CAdvancedSettings::Initialize()
{
  if (m_initialized)
    return;

  m_audioApplyDrc = -1.0f;

  //default hold time of 25 ms, this allows a 20 hertz sine to pass undistorted
  m_limiterHold = 0.025f;
  m_limiterRelease = 0.1f;

  m_seekSteps = { 10, 30, 60, 180, 300, 600, 1800 };

  m_audioDefaultPlayer = "paplayer";
  m_audioPlayCountMinimumPercent = 90.0f;

  m_videoSubsDelayRange = 60;
  m_videoSubsDelayStep = 0.1f;
  m_videoAudioDelayRange = 10;
  m_videoAudioDelayStep = 0.025f;
  m_videoUseTimeSeeking = true;
  m_videoSmoothPercentToTimeSeeking = true;
  m_videoTimeSeekForward = 30;
  m_videoTimeSeekBackward = -30;
  m_videoTimeSeekForwardBig = 600;
  m_videoTimeSeekBackwardBig = -600;
  m_videoPercentSeekForward = 2;
  m_videoPercentSeekBackward = -2;
  m_videoPercentSeekForwardBig = 10;
  m_videoPercentSeekBackwardBig = -10;

  m_videoPPFFmpegPostProc = "ha:128:7,va,dr";
  m_videoDefaultPlayer = "VideoPlayer";
  m_videoIgnoreSecondsAtStart = 3*60;
  m_videoIgnorePercentAtEnd   = 8.0f;
  m_videoContentGeometryVariesShare = 0.10f;
  m_videoPlayCountMinimumPercent = 90.0f;
  m_videoVDPAUScaling = -1;
  m_videoNonLinStretchRatio = 0.5f;
  m_videoAutoScaleMaxFps = 30.0f;
  m_videoVDPAUtelecine = false;
  m_videoVDPAUdeintSkipChromaHD = false;
  m_DXVACheckCompatibility = false;
  m_DXVACheckCompatibilityPresent = false;
  m_videoFpsDetect = 1;
  m_videoDebugGraph = false;
  m_videoDebugGraphLogScale = true;
  m_videoDebugGraphSweep = true;
  m_videoDebugGraphFrameTypes = false;
  m_videoDebugGraphHeight = 35;
  m_videoDebugGraphAudio = 0;
  m_videoDebugRecord = false;
  m_gamesPacingMarginMs = 2.5f;
  m_minTempo = 0.8f;
  m_maxTempo = 1.55f;
  m_videoPreferStereoStream = false;

  m_videoDebugThreads = false;
  m_videoDebugThreadsCount = 5;
  m_videoDebugThreadsCores = false;
  m_videoDebugThreadsGraph = 0;
  m_videoDebugSystem = false;
  m_videoDebugFrames = false;
  m_videoDebugSystemGraph = false;
  m_videoDebugSyncGraph = false;
  m_videoDebugNetworkGraph = false;
  m_videoDebugBufferGraph = false;
  m_videoDebugPictureGraph = false;
  m_videoDebugThreadGraph = false;
  m_videoDebugAlarm = false;
  m_videoDebugLines = ~0u;
  m_videoDebugTextSize = 100;
  m_videoDebugTextBackdrop = 0;
  m_videoDebugTextPosition = 0;
  m_videoDebugHighlight = false;
  m_videoDebugHideLines = false;
  m_videoDebugVerdictProblems = false;
  m_videoDebugBottomLines = 0;
  m_videoDebugGraphicsPosition = 1;
  m_videoDebugGraphicsSize = 100;
  m_videoDebugGraphicsPixels = 1;
  m_videoDebugGraphicsMinutes = 8;

  m_videoDefaultLatency = 0.0;
  m_videoDefaultHdrExtraLatency = 0.0;

  m_musicUseTimeSeeking = true;
  m_musicTimeSeekForward = 10;
  m_musicTimeSeekBackward = -10;
  m_musicTimeSeekForwardBig = 60;
  m_musicTimeSeekBackwardBig = -60;
  m_musicPercentSeekForward = 1;
  m_musicPercentSeekBackward = -1;
  m_musicPercentSeekForwardBig = 10;
  m_musicPercentSeekBackwardBig = -10;

  m_slideshowPanAmount = 2.5f;
  m_slideshowZoomAmount = 5.0f;
  m_slideshowBlackBarCompensation = 20.0f;

  m_songInfoDuration = 10;

  m_cddbAddress = "gnudb.gnudb.org";
  m_addSourceOnTop = false;

  m_handleMounting = CServiceBroker::GetAppParams()->IsStandAlone();

  m_fullScreenOnMovieStart = true;

  m_videoFilenameAttributePairsRegExp = R"([\[{]\s*(?<key>\w+)\s*[=\-](?<value>[^\]}]+)[\]}])";
  m_videoCleanDateTimeRegExp = "(.*[^ _\\,\\.\\(\\)\\[\\]\\-])[ _\\.\\(\\)\\[\\]\\-]+(19[0-9][0-9]|20[0-9][0-9])([ _\\,\\.\\(\\)\\[\\]\\-]|[^0-9]$)?";

  m_videoCleanStringRegExps.clear();
  m_videoCleanStringRegExps.emplace_back(
      "[ "
      "_\\,\\.\\(\\)\\[\\]\\-](10bit|480p|480i|576p|576i|720p|720i|1080p|1080i|2160p|3d|aac|ac3|"
      "aka|atmos|avi|bd5|bdrip|bdremux|bluray|brrip|cam|cd[1-9]|custom|dc|ddp|divx|divx5|"
      "dolbydigital|dolbyvision|dsr|dsrip|dts|dts-hdma|dts-hra|dts-x|dv|dvd|dvd5|dvd9|dvdivx|"
      "dvdrip|dvdscr|dvdscreener|extended|fragment|fs|h264|h265|hdr|hdr10|hevc|hddvd|hdrip|"
      "hdtv|hdtvrip|hrhd|hrhdtv|internal|limited|multisubs|nfofix|ntsc|ogg|ogm|pal|pdtv|proper|"
      "r3|r5|read.nfo|remastered|remux|repack|rerip|retail|screener|se|svcd|tc|telecine|"
      "telesync|truehd|ts|uhd|unrated|ws|x264|x265|xvid|xvidvd|xxx|web-dl|webrip|www.www|"
      "\\[.*\\])([ _\\,\\.\\(\\)\\[\\]\\-]|$)");
  m_videoCleanStringRegExps.emplace_back("(\\[.*\\])");

  // this vector will be inserted at the end to
  // m_moviesExcludeFromScanRegExps, m_tvshowExcludeFromScanRegExps and
  // m_audioExcludeFromScanRegExps
  m_allExcludeFromScanRegExps.clear();
  m_allExcludeFromScanRegExps.emplace_back("[\\/].+\\.ite[\\/]"); // ignore itunes extras dir
  m_allExcludeFromScanRegExps.emplace_back("[\\/]\\.\\_");
  m_allExcludeFromScanRegExps.emplace_back("\\.DS_Store");
  m_allExcludeFromScanRegExps.emplace_back("\\.AppleDouble");
  m_allExcludeFromScanRegExps.emplace_back("\\@eaDir"); // auto generated by DSM (Synology)

  m_moviesExcludeFromScanRegExps.clear();
  m_moviesExcludeFromScanRegExps.emplace_back("-trailer");
  m_moviesExcludeFromScanRegExps.emplace_back("[!-._ \\\\/]sample[-._ \\\\/]");
  m_moviesExcludeFromScanRegExps.emplace_back("[\\/](proof|subs)[\\/]");
  m_moviesExcludeFromScanRegExps.insert(m_moviesExcludeFromScanRegExps.end(),
                                        m_allExcludeFromScanRegExps.begin(),
                                        m_allExcludeFromScanRegExps.end());


  m_tvshowExcludeFromScanRegExps.clear();
  m_tvshowExcludeFromScanRegExps.emplace_back("[!-._ \\\\/]sample[-._ \\\\/]");
  m_tvshowExcludeFromScanRegExps.insert(m_tvshowExcludeFromScanRegExps.end(),
                                        m_allExcludeFromScanRegExps.begin(),
                                        m_allExcludeFromScanRegExps.end());


  m_audioExcludeFromScanRegExps.clear();
  m_audioExcludeFromScanRegExps.insert(m_audioExcludeFromScanRegExps.end(),
                                        m_allExcludeFromScanRegExps.begin(),
                                        m_allExcludeFromScanRegExps.end());

  m_folderStackStrings = {
      "^(.+?)[ _.-]*((?:cd|dvd|p(?:(?:ar)?t)|dis[ck])[ _.-]*[0-9])$",
      "()((?:p(?:(?:ar)?t)[ _.-]*[0-9]))$",
  };
  m_folderStackRegExps = CompileRegexes(m_folderStackStrings);

  m_videoStackStrings = {
      "(.*?)([ _.-]*(?:cd|dvd|p(?:(?:ar)?t)|dis[ck]|file)[ _.-]*[0-9]+)(.*?)(\\.[^.]+)$",
      "(.*?)([ _.-]*(?:cd|dvd|p(?:(?:ar)?t)|dis[ck])[ _.-]*[a-h])(.*?)(\\.[^.]+)$",
      "^(.+)((?:[ ._-]|(?<=\\)))[a-h])()(\\.[^.]+)$",
      // This one is a bit too greedy to enable by default.  It will stack sequels
      // in a flat dir structure, but is perfectly safe in a dir-per-vid one.
      // "(.*?)([ ._-]*[0-9])(.*?)(\\.[^.]+)$",
  };
  m_videoStackRegExps = CompileRegexes(m_videoStackStrings);

  m_tvshowEnumRegExps.clear();
  // foo.s01.e01, foo.s01_e01, S01E02 foo, S01 - E02, S01xE02
  m_tvshowEnumRegExps.emplace_back(
      false, "s([0-9]+)[ ._x-]*e([0-9]+(?:(?:[a-i]|\\.[1-9])(?![0-9]))?)([^\\\\/]*)$");
  // foo.ep01, foo.EP_01, foo.E01
  m_tvshowEnumRegExps.emplace_back(
      false, "[\\._ -]?()e(?:p[ ._-]?)?([0-9]+(?:(?:[a-i]|\\.[1-9])(?![0-9]))?)([^\\\\/]*)$");
  // foo.yyyy.mm.dd.* (byDate=true), in the file's name. A date in a folder's name is looked for
  // further down, so that it doesn't win over an episode's number in the file's name.
  m_tvshowEnumRegExps.emplace_back(true,
                                   "([0-9]{4})[\\.-]([0-9]{2})[\\.-]([0-9]{2})(?=[^\\\\/]*$)");
  // foo.mm.dd.yyyy.* (byDate=true), in the file's name
  m_tvshowEnumRegExps.emplace_back(true,
                                   "([0-9]{2})[\\.-]([0-9]{2})[\\.-]([0-9]{4})(?=[^\\\\/]*$)");
  // foo.1x09* or just /1x09*
  m_tvshowEnumRegExps.emplace_back(
      false, "[\\\\/\\._ \\[\\(-]([0-9]+)x([0-9]+(?:(?:[a-i]|\\.[1-9])(?![0-9]))?)([^\\\\/]*)$");
  // Part I, Pt.VI, Part 1
  m_tvshowEnumRegExps.emplace_back(false,
                                   "[\\\\/._ -]p(?:ar)?t[_. -]()([ivx]+|[0-9]+)([._ -][^\\\\/]*)$");
  // This regexp is for matching special episodes by their title, e.g. foo.special.mp4
  m_tvshowEnumRegExps.emplace_back(false, "[\\\\/]([^\\\\/]+)\\.special\\.[a-z0-9]+$", 0, true);
  // foo/yyyy.mm.dd/*, foo/mm.dd.yyyy/* (byDate=true), a date in a folder's name. It still wins
  // over the greedy pattern below, which would take a year in the file's name for an episode.
  m_tvshowEnumRegExps.emplace_back(true, "([0-9]{4})[\\.-]([0-9]{2})[\\.-]([0-9]{2})");
  m_tvshowEnumRegExps.emplace_back(true, "([0-9]{2})[\\.-]([0-9]{2})[\\.-]([0-9]{4})");

  // foo.103*, 103 foo
  // This regex is greedy and will match years in show names.  It should always be last.
  m_tvshowEnumRegExps.emplace_back(
      false,
      "[\\\\/\\._ -]([0-9]+)([0-9][0-9](?:(?:[a-i]|\\.[1-9])(?![0-9]))?)([\\._ -][^\\\\/]*)$");

  // E02, _E02, -E02, x02 or -02 after an episode. An episode's number has at most three digits, so
  // a date or a codec after one (_2023-11-05, _x264) gives no more episodes.
  m_tvshowMultiPartEnumRegExp = "^([-_]?e|x|-)([0-9]{1,3})(?![0-9])(.*)";

  // Build regex inserting local specific spelling of disc (xxx)
  // [ _.-]*\((?:xxx|dis[ck])[ _.-]*\d{1,3}\)$
  std::string localeDiscStr{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(427)};
  if (!localeDiscStr.empty())
    localeDiscStr = EscapeSpecialChars(localeDiscStr) + "|";
  m_titleTrailingPartNumberRegExp =
      R"([ _.-]*\((?:)" + localeDiscStr + R"(dis[ck])[ _.-]*\d{1,3}\)$)";

  // Build regex inserting local specific spelling of disc (xxx)
  // \/?:cd|dvd|xxx|dis[ck][ _.-]*([0-9]+)$
  m_trailingPartNumberRegExp =
      R"([\\\/](?:cd|dvd|)" + localeDiscStr + R"(dis[ck])[ _.-]*(\d{1,3})$)";

  m_remoteDelay = 3;
  m_bScanIRServer = false;

  m_playlistAsFolders = true;
  m_detectAsUdf = false;

  m_fanartRes = 1080;
  m_imageRes = 720;
  m_imageScalingAlgorithm = CPictureScalingAlgorithm::Default;
  m_imageQualityJpeg = 4;

  m_sambaclienttimeout = 30;
  m_sambadoscodepage = "";
  m_sambastatfiles = true;

  m_bHTTPDirectoryStatFilesize = false;

  m_bFTPThumbs = false;

  m_bShoutcastArt = true;

  m_musicThumbs = "folder.jpg|Folder.jpg|folder.JPG|Folder.JPG|cover.jpg|Cover.jpg|cover.jpeg|thumb.jpg|Thumb.jpg|thumb.JPG|Thumb.JPG";

  m_bMusicLibraryAllItemsOnBottom = false;
  m_bMusicLibraryCleanOnUpdate = false;
  m_bMusicLibraryArtistSortOnUpdate = false;
  m_iMusicLibraryRecentlyAddedItems = 25;
  m_strMusicLibraryAlbumFormat = "";
  m_prioritiseAPEv2tags = false;
  m_musicItemSeparator = " / ";
  m_musicArtistSeparators = { ";", " feat. ", " ft. " };
  m_videoItemSeparator = " / ";
  m_iMusicLibraryDateAdded = 1; // prefer mtime over ctime and current time
  m_bMusicLibraryUseISODates = false;
  m_bMusicLibraryArtistNavigatesToSongs = false;

  m_bVideoLibraryAllItemsOnBottom = false;
  m_iVideoLibraryRecentlyAddedItems = 25;
  m_bVideoLibraryCleanOnUpdate = false;
  m_bVideoLibraryUseFastHash = true;
  m_bVideoScannerIgnoreErrors = false;
  m_metadataSourcesPriv = "tmdb|imdb|tvdb|anidb|";
  m_iVideoLibraryDateAdded = 1; // prefer mtime over ctime and current time
  m_minimumEpisodePlaylistDuration = 5 * 60; // 5 minutes
  m_disableEpisodeRanges = false;
  m_parseBlurayProjectFile = true;

  m_caseSensitiveLocalArtMatch = true; // case sensitive local art matching
  m_bNoRemoteArtWithLocalScraper =
      false; // If local nfo file refers to online art, it will be retrieved
  m_ignoreFolderNamesInArchives =
      true; // Whether the folder name inside an archive (if present) should be ignored when determining the movie name

  m_iEpgUpdateCheckInterval = 300; /* Check every X seconds, if EPG data need to be updated. This does not mean that
                                      every X seconds an EPG update is actually triggered, it's just the interval how
                                      often to check whether an update should be triggered. If this value is greater
                                      than GUI setting 'epg.epgupdate' value, then EPG updates will done with the value
                                      specified for 'updatecheckinterval', effectively overriding the GUI setting's value. */
  m_iEpgCleanupInterval = 900; /* Remove old entries from the EPG every X seconds */
  m_iEpgActiveTagCheckInterval = 60; /* Check for updated active tags every X seconds */
  m_iEpgRetryInterruptedUpdateInterval = 30; /* Retry an interrupted EPG update after X seconds */
  m_iEpgUpdateEmptyTagsInterval = 7200; /* If a TV channel has no EPG data, try to obtain data for that channel every
                                           X seconds. This overrides the GUI setting 'epg.epgupdate' value, but only
                                           for channels without EPG data. If this value is less than 'updatecheckinterval'
                                           value, then data update will be done with the interval specified by
                                           'updatecheckinterval'.
                                           Example 1: epg.epgupdate = 120 (minutes!), updatecheckinterval = 300,
                                                      updateemptytagsinterval = 60 => trigger an EPG update for every
                                                      channel without EPG data every 5 minutes and trigger an EPG update
                                                      for every channel with EPG data every 2 hours.
                                           Example 2: epg.epgupdate = 120 (minutes!), updatecheckinterval = 300,
                                                      updateemptytagsinterval = 3600 => trigger an EPG update for every
                                                      channel without EPG data every 2 hours and trigger an EPG update
                                                      for every channel with EPG data every 1 hour. */
  m_bEpgDisplayUpdatePopup = true; /* Display a progress popup while updating EPG data from clients */
  m_bEpgDisplayIncrementalUpdatePopup = false; /* Display a progress popup while doing incremental EPG updates, but
                                                  only if 'displayupdatepopup' is also enabled. */

  m_bEdlMergeShortCommBreaks = false;      // Off by default
  m_EdlDisplayCommbreakNotifications = true; // On by default
  m_iEdlMaxCommBreakLength = 8 * 30 + 10;  // Just over 8 * 30 second commercial break.
  m_iEdlMinCommBreakLength = 3 * 30;       // 3 * 30 second commercial breaks.
  m_iEdlMaxCommBreakGap = 4 * 30;          // 4 * 30 second commercial breaks.
  m_iEdlMaxStartGap = 5 * 60;              // 5 minutes.
  m_iEdlCommBreakAutowait = 0;             // Off by default
  m_iEdlCommBreakAutowind = 0;             // Off by default

  m_curlconnecttimeout = 30;
  m_curllowspeedtime = 20;
  m_curlretries = 2;
  m_curlKeepAliveInterval = 30;
  m_curlDisableIPV6 = false;      //Certain hardware/OS combinations have trouble
                                  //with ipv6.
  m_curlDisableHTTP2 = false;

#if defined(TARGET_WINDOWS_DESKTOP)
  m_minimizeToTray = false;
#endif
#if defined(TARGET_DARWIN_EMBEDDED)
  m_startFullScreen = true;
#else
  m_startFullScreen = false;
#endif
  m_showExitButton = true;
  m_splashImage = true;

  m_playlistRetries = 100;
  m_playlistTimeout = 20; // 20 seconds timeout
  m_GLRectangleHack = false;
  m_iSkipLoopFilter = 0;
  m_bVirtualShares = true;

  m_cpuTempCmd = "";
  m_gpuTempCmd = "";

  m_powerdownCommand = "";
  m_rebootCommand = "";
  m_suspendCommand = "";
  m_hibernateCommand = "";
#if defined(TARGET_DARWIN)
  // default for osx is fullscreen always on top
  m_alwaysOnTop = true;
#else
  // default for windows is not always on top
  m_alwaysOnTop = false;
#endif

  m_iPVRTimeCorrection             = 0;
  m_iPVRInfoToggleInterval = 5000;
  m_bPVRChannelIconsAutoScan       = true;
  m_bPVRAutoScanIconsUserSet       = false;
  m_iPVRNumericChannelSwitchTimeout = 2000;
  m_iPVRTimeshiftThreshold = 10;
  m_bPVRTimeshiftSimpleOSD = true;
  m_PVRDefaultSortOrder.sortBy = SortBy::DATE;
  m_PVRDefaultSortOrder.sortOrder = SortOrder::DESCENDING;

  m_addonPackageFolderSize = 200;

  m_jsonOutputCompact = true;
  m_jsonTcpPort = 9090;

  m_enableMultimediaKeys = false;

  m_canWindowed = true;
  m_guiVisualizeDirtyRegions = false;
  m_guiAlgorithmDirtyRegions = 3;
  m_guiSmartRedraw = false;
  m_airTunesPort = 36666;
  m_airPlayPort = 36667;

  m_databaseMusic.Reset();
  m_databaseVideo.Reset();

  m_useLocaleCollation = true;

  m_pictureExtensions =
      ".png|.jpg|.jpeg|.bmp|.gif|.ico|.tif|.tiff|.tga|.pcx|.cbz|.zip|.rss|.webp|.jp2|.apng|.avif|.heif|.heic";
  m_musicExtensions = ".b4s|.nsv|.m4a|.flac|.aac|.strm|.pls|.rm|.rma|.mpa|.wav|.wma|.ogg|.mp3|.mp2|.m3u|.gdm|.imf|.m15|.sfx|.uni|.ac3|.dts|.cue|.aif|.aiff|.wpl|.xspf|.ape|.mac|.mpc|.mp+|.mpp|.shn|.zip|.wv|.dsp|.xsp|.xwav|.waa|.wvs|.wam|.gcm|.idsp|.mpdsp|.mss|.spt|.rsd|.sap|.cmc|.cmr|.dmc|.mpt|.mpd|.rmt|.tmc|.tm8|.tm2|.oga|.url|.pxml|.tta|.rss|.wtv|.mka|.tak|.opus|.dff|.dsf|.m4b|.dtshd";
  m_videoExtensions = ".m4v|.3g2|.3gp|.nsv|.tp|.ts|.ty|.strm|.pls|.rm|.rmvb|.mpd|.m3u|.m3u8|.ifo|.mov|.qt|.divx|.xvid|.bivx|.vob|.nrg|.img|.iso|.udf|.pva|.wmv|.asf|.asx|.ogm|.m2v|.avi|.bin|.dat|.mpg|.mpeg|.mp4|.mkv|.mk3d|.avc|.vp3|.svq3|.nuv|.viv|.dv|.fli|.flv|.001|.wpl|.xspf|.zip|.vdr|.dvr-ms|.xsp|.mts|.m2t|.m2ts|.evo|.ogv|.sdp|.avs|.rec|.url|.pxml|.vc1|.h264|.rcv|.rss|.mpls|.mpl|.webm|.bdmv|.bdm|.wtv|.trp|.f4v";
  m_subtitlesExtensions = ".utf|.utf8|.utf-8|.sub|.srt|.smi|.rt|.txt|.ssa|.text|.ssa|.aqt|.jss|."
                          "ass|.vtt|.idx|.ifo|.zip|.sup";
  m_archiveExtensions = ".tgz|.tbz2|.xz|.7z|.bz2|.gz|.tar|.rar|.zip";
  m_compoundArchiveExtensions = ".tar.bz2|.tar.gz|.tar.xz";
  m_discStubExtensions = ".disc";
  // internal music extensions
  m_musicExtensions += "|.cdda";
  // internal video extensions
  m_videoExtensions += "|.pvr";

  m_stereoscopicregex_3d = "[-. _]3d[-. _]";
  m_stereoscopicregex_sbs = "[-. _]h?sbs[-. _]";
  m_stereoscopicregex_tab = "[-. _]h?tab[-. _]";

  m_logLevelHint = m_logLevel = LOG_LEVEL_NORMAL;

  m_openGlDebugging = false;

  m_userAgent = CSysInfo::GetUserAgent();

  m_nfsTimeout = 30;
  m_nfsRetries = -1;
  m_nfsMaxConnections = 4;
  m_smbMaxConnections = 4;

  m_initialized = true;
}

bool CAdvancedSettings::Load(const CProfileManager &profileManager)
{
  // NOTE: This routine should NOT set the default of any of these parameters
  //       it should instead use the versions of GetString/Integer/Float that
  //       don't take defaults in.  Defaults are set in the constructor above
  Initialize(); // In case of profile switch.
  ParseSettingsFile("special://xbmc/system/advancedsettings.xml");
  for (const auto& file : m_settingsFiles)
    ParseSettingsFile(file);

  ParseSettingsFile(profileManager.GetUserDataItem("advancedsettings.xml"));

  // Add the list of disc stub extensions (if any) to the list of video extensions
  if (!m_discStubExtensions.empty())
    m_videoExtensions += "|" + m_discStubExtensions;

  // Built after parsing so the defaults apply without an advancedsettings.xml or a
  // <videoscanner> section.
  StringUtils::ToLower(m_metadataSourcesPriv);
  m_videoScannerMetadataSources.clear();
  for (auto& source : StringUtils::Split(m_metadataSourcesPriv, '|'))
  {
    if (!source.empty())
      m_videoScannerMetadataSources.insert(std::move(source));
  }

  return true;
}

void CAdvancedSettings::ParseSettingsFile(const std::string &file)
{
  CXBMCTinyXML advancedXML;
  if (!CFileUtils::Exists(file))
  {
    CLog::Log(LOGINFO, "No settings file to load ({})", file);
    return;
  }

  if (!advancedXML.LoadFile(file))
  {
    CLog::Log(LOGERROR, "Error loading {}, Line {}\n{}", file, advancedXML.ErrorRow(),
              advancedXML.ErrorDesc());
    return;
  }

  const TiXmlElement* pRootElement = advancedXML.RootElement();
  if (!pRootElement || StringUtils::CompareNoCase(pRootElement->Value(), "advancedsettings") != 0)
  {
    CLog::Log(LOGERROR, "Error loading {}, no <advancedsettings> node", file);
    return;
  }

  // succeeded - tell the user it worked
  CLog::Log(LOGINFO, "Loaded settings file from {}", file);

  //Make a copy of the AS.xml and hide advancedsettings passwords
  CXBMCTinyXML advancedXMLCopy(advancedXML);
  TiXmlNode *pRootElementCopy = advancedXMLCopy.RootElement();
  for (const auto& dbname : { "videodatabase", "musicdatabase", "tvdatabase", "epgdatabase" })
  {
    TiXmlNode *db = pRootElementCopy->FirstChild(dbname);
    if (db)
    {
      TiXmlNode *passTag = db->FirstChild("pass");
      if (passTag)
      {
        TiXmlNode *pass = passTag->FirstChild();
        if (pass)
        {
          passTag->RemoveChild(pass);
          passTag->LinkEndChild(new TiXmlText("*****"));
        }
      }
    }
  }
  TiXmlNode *network = pRootElementCopy->FirstChild("network");
  if (network)
  {
    TiXmlNode *passTag = network->FirstChild("httpproxypassword");
    if (passTag)
    {
      TiXmlNode *pass = passTag->FirstChild();
      if (pass)
      {
        passTag->RemoveChild(pass);
        passTag->LinkEndChild(new TiXmlText("*****"));
      }
    }
  }

  // Dump contents of copied AS.xml to debug log
  TiXmlPrinter printer;
  printer.SetLineBreak("\n");
  printer.SetIndent("  ");
  advancedXMLCopy.Accept(&printer);
  // redact User/pass in URLs
  std::regex redactRe("(\\w+://)\\S+:\\S+@");
  CLog::Log(LOGINFO, "Contents of {} are...\n{}", file,
            std::regex_replace(printer.CStr(), redactRe, "$1USERNAME:PASSWORD@"));

  const TiXmlElement* pElement = pRootElement->FirstChildElement("audio");
  if (pElement)
  {
    XMLUtils::GetString(pElement, "defaultplayer", m_audioDefaultPlayer);
    // 101 on purpose - can be used to never automark as watched
    XMLUtils::GetFloat(pElement, "playcountminimumpercent", m_audioPlayCountMinimumPercent, 0.0f, 101.0f);

    XMLUtils::GetBoolean(pElement, "usetimeseeking", m_musicUseTimeSeeking);
    XMLUtils::GetInt(pElement, "timeseekforward", m_musicTimeSeekForward, 0, 6000);
    XMLUtils::GetInt(pElement, "timeseekbackward", m_musicTimeSeekBackward, -6000, 0);
    XMLUtils::GetInt(pElement, "timeseekforwardbig", m_musicTimeSeekForwardBig, 0, 6000);
    XMLUtils::GetInt(pElement, "timeseekbackwardbig", m_musicTimeSeekBackwardBig, -6000, 0);

    XMLUtils::GetInt(pElement, "percentseekforward", m_musicPercentSeekForward, 0, 100);
    XMLUtils::GetInt(pElement, "percentseekbackward", m_musicPercentSeekBackward, -100, 0);
    XMLUtils::GetInt(pElement, "percentseekforwardbig", m_musicPercentSeekForwardBig, 0, 100);
    XMLUtils::GetInt(pElement, "percentseekbackwardbig", m_musicPercentSeekBackwardBig, -100, 0);

    const TiXmlElement* pAudioExcludes = pElement->FirstChildElement("excludefromlisting");
    if (pAudioExcludes)
      GetCustomRegexps(pAudioExcludes, m_audioExcludeFromListingRegExps);

    pAudioExcludes = pElement->FirstChildElement("excludefromscan");
    if (pAudioExcludes)
      GetCustomRegexps(pAudioExcludes, m_audioExcludeFromScanRegExps);

    XMLUtils::GetFloat(pElement, "applydrc", m_audioApplyDrc);

    XMLUtils::GetFloat(pElement, "limiterhold", m_limiterHold, 0.0f, 100.0f);
    XMLUtils::GetFloat(pElement, "limiterrelease", m_limiterRelease, 0.001f, 100.0f);
    XMLUtils::GetUInt(pElement, "maxpassthroughoffsyncduration", m_maxPassthroughOffSyncDuration,
                      20, 80);
    XMLUtils::GetBoolean(pElement, "allowmultichannelfloat", m_AllowMultiChannelFloat);
    XMLUtils::GetBoolean(pElement, "superviseaudiodelay", m_superviseAudioDelay);
  }

  pElement = pRootElement->FirstChildElement("x11");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "omlsync", m_omlSync);
  }

  pElement = pRootElement->FirstChildElement("video");
  if (pElement)
  {
    XMLUtils::GetString(pElement, "stereoscopicregex3d", m_stereoscopicregex_3d);
    XMLUtils::GetString(pElement, "stereoscopicregexsbs", m_stereoscopicregex_sbs);
    XMLUtils::GetString(pElement, "stereoscopicregextab", m_stereoscopicregex_tab);
    XMLUtils::GetFloat(pElement, "subsdelayrange", m_videoSubsDelayRange, 10, 600);
    XMLUtils::GetFloat(pElement, "subsdelaystep", m_videoSubsDelayStep, 0, 1.0f);
    XMLUtils::GetFloat(pElement, "audiodelayrange", m_videoAudioDelayRange, 10, 600);
    XMLUtils::GetFloat(pElement, "audiodelaystep", m_videoAudioDelayStep, 0, 1.0f);
    XMLUtils::GetString(pElement, "defaultplayer", m_videoDefaultPlayer);
    XMLUtils::GetBoolean(pElement, "fullscreenonmoviestart", m_fullScreenOnMovieStart);
    // 101 on purpose - can be used to never automark as watched
    XMLUtils::GetFloat(pElement, "playcountminimumpercent", m_videoPlayCountMinimumPercent, 0.0f, 101.0f);
    XMLUtils::GetInt(pElement, "ignoresecondsatstart", m_videoIgnoreSecondsAtStart, 0, 900);
    XMLUtils::GetFloat(pElement, "ignorepercentatend", m_videoIgnorePercentAtEnd, 0, 100.0f);
    XMLUtils::GetFloat(pElement, "contentgeometryvariesshare", m_videoContentGeometryVariesShare,
                       0.0f, 1.0f);

    XMLUtils::GetBoolean(pElement, "usetimeseeking", m_videoUseTimeSeeking);
    XMLUtils::GetBoolean(pElement, "smoothpercenttotimeseeking", m_videoSmoothPercentToTimeSeeking);
    XMLUtils::GetInt(pElement, "timeseekforward", m_videoTimeSeekForward, 0, 6000);
    XMLUtils::GetInt(pElement, "timeseekbackward", m_videoTimeSeekBackward, -6000, 0);
    XMLUtils::GetInt(pElement, "timeseekforwardbig", m_videoTimeSeekForwardBig, 0, 6000);
    XMLUtils::GetInt(pElement, "timeseekbackwardbig", m_videoTimeSeekBackwardBig, -6000, 0);

    XMLUtils::GetInt(pElement, "percentseekforward", m_videoPercentSeekForward, 0, 100);
    XMLUtils::GetInt(pElement, "percentseekbackward", m_videoPercentSeekBackward, -100, 0);
    XMLUtils::GetInt(pElement, "percentseekforwardbig", m_videoPercentSeekForwardBig, 0, 100);
    XMLUtils::GetInt(pElement, "percentseekbackwardbig", m_videoPercentSeekBackwardBig, -100, 0);

    const TiXmlElement* pVideoExcludes = pElement->FirstChildElement("excludefromlisting");
    if (pVideoExcludes)
      GetCustomRegexps(pVideoExcludes, m_videoExcludeFromListingRegExps);

    pVideoExcludes = pElement->FirstChildElement("excludefromscan");
    if (pVideoExcludes)
      GetCustomRegexps(pVideoExcludes, m_moviesExcludeFromScanRegExps);

    pVideoExcludes = pElement->FirstChildElement("excludetvshowsfromscan");
    if (pVideoExcludes)
      GetCustomRegexps(pVideoExcludes, m_tvshowExcludeFromScanRegExps);

    pVideoExcludes = pElement->FirstChildElement("cleanstrings");
    if (pVideoExcludes)
      GetCustomRegexps(pVideoExcludes, m_videoCleanStringRegExps);

    XMLUtils::GetString(pElement, "filenameattributepairs", m_videoFilenameAttributePairsRegExp);
    XMLUtils::GetString(pElement,"cleandatetime", m_videoCleanDateTimeRegExp);
    XMLUtils::GetString(pElement,"ppffmpegpostprocessing",m_videoPPFFmpegPostProc);
    XMLUtils::GetInt(pElement,"vdpauscaling",m_videoVDPAUScaling);
    XMLUtils::GetFloat(pElement, "nonlinearstretchratio", m_videoNonLinStretchRatio, 0.01f, 1.0f);
    XMLUtils::GetFloat(pElement, "autoscalemaxfps", m_videoAutoScaleMaxFps, 0.0f, 1000.0f);
    XMLUtils::GetBoolean(pElement,"vdpauInvTelecine",m_videoVDPAUtelecine);
    XMLUtils::GetBoolean(pElement,"vdpauHDdeintSkipChroma",m_videoVDPAUdeintSkipChromaHD);
    XMLUtils::GetBoolean(pElement, "bypasscodecprofile", m_videoBypassCodecProfile);

    const TiXmlElement* pAdjustRefreshrate = pElement->FirstChildElement("adjustrefreshrate");
    if (pAdjustRefreshrate)
    {
      const TiXmlElement* pRefreshOverride = pAdjustRefreshrate->FirstChildElement("override");
      while (pRefreshOverride)
      {
        RefreshOverride refreshOverride = {};

        float fps;
        if (XMLUtils::GetFloat(pRefreshOverride, "fps", fps))
        {
          refreshOverride.fpsmin = fps - 0.01f;
          refreshOverride.fpsmax = fps + 0.01f;
        }

        float fpsmin;
        float fpsmax;
        if (XMLUtils::GetFloat(pRefreshOverride, "fpsmin", fpsmin) &&
            XMLUtils::GetFloat(pRefreshOverride, "fpsmax", fpsmax))
        {
          refreshOverride.fpsmin = fpsmin;
          refreshOverride.fpsmax = fpsmax;
        }

        float refresh;
        if (XMLUtils::GetFloat(pRefreshOverride, "refresh", refresh))
        {
          refreshOverride.refreshmin = refresh - 0.01f;
          refreshOverride.refreshmax = refresh + 0.01f;
        }

        float refreshmin;
        float refreshmax;
        if (XMLUtils::GetFloat(pRefreshOverride, "refreshmin", refreshmin) &&
            XMLUtils::GetFloat(pRefreshOverride, "refreshmax", refreshmax))
        {
          refreshOverride.refreshmin = refreshmin;
          refreshOverride.refreshmax = refreshmax;
        }

        const bool fpsCorrect =
            (refreshOverride.fpsmin > 0.0f && refreshOverride.fpsmax >= refreshOverride.fpsmin);
        const bool refreshCorrect = (refreshOverride.refreshmin > 0.0f &&
                                     refreshOverride.refreshmax >= refreshOverride.refreshmin);

        if (fpsCorrect && refreshCorrect)
          m_videoAdjustRefreshOverrides.emplace_back(refreshOverride);
        else
          CLog::Log(LOGWARNING,
                    "Ignoring malformed refreshrate override, fpsmin:{:f} fpsmax:{:f} "
                    "refreshmin:{:f} refreshmax:{:f}",
                    refreshOverride.fpsmin, refreshOverride.fpsmax, refreshOverride.refreshmin,
                    refreshOverride.refreshmax);

        pRefreshOverride = pRefreshOverride->NextSiblingElement("override");
      }

      const TiXmlElement* pRefreshFallback = pAdjustRefreshrate->FirstChildElement("fallback");
      while (pRefreshFallback)
      {
        RefreshOverride fallback = {};
        fallback.fallback = true;

        float refresh;
        if (XMLUtils::GetFloat(pRefreshFallback, "refresh", refresh))
        {
          fallback.refreshmin = refresh - 0.01f;
          fallback.refreshmax = refresh + 0.01f;
        }

        float refreshmin;
        float refreshmax;
        if (XMLUtils::GetFloat(pRefreshFallback, "refreshmin", refreshmin) &&
            XMLUtils::GetFloat(pRefreshFallback, "refreshmax", refreshmax))
        {
          fallback.refreshmin = refreshmin;
          fallback.refreshmax = refreshmax;
        }

        if (fallback.refreshmin > 0.0f && fallback.refreshmax >= fallback.refreshmin)
          m_videoAdjustRefreshOverrides.push_back(fallback);
        else
          CLog::Log(LOGWARNING,
                    "Ignoring malformed refreshrate fallback, fpsmin:{:f} fpsmax:{:f} "
                    "refreshmin:{:f} refreshmax:{:f}",
                    fallback.fpsmin, fallback.fpsmax, fallback.refreshmin, fallback.refreshmax);

        pRefreshFallback = pRefreshFallback->NextSiblingElement("fallback");
      }
    }

    m_DXVACheckCompatibilityPresent = XMLUtils::GetBoolean(pElement,"checkdxvacompatibility", m_DXVACheckCompatibility);

    //0 = disable fps detect, 1 = only detect on timestamps with uniform spacing, 2 detect on all timestamps
    XMLUtils::GetInt(pElement, "fpsdetect", m_videoFpsDetect, 0, 2);
    XMLUtils::GetFloat(pElement, "mintempo", m_minTempo, 0.5, 0.8);
    XMLUtils::GetFloat(pElement, "maxtempo", m_maxTempo, 1.5, 2.0);
    XMLUtils::GetBoolean(pElement, "preferstereostream", m_videoPreferStereoStream);

    // Store global display latency settings
    const TiXmlElement* pVideoLatency = pElement->FirstChildElement("latency");
    if (pVideoLatency)
    {
      float refresh, refreshmin, refreshmax;
      const TiXmlElement* pRefreshVideoLatency = pVideoLatency->FirstChildElement("refresh");

      while (pRefreshVideoLatency)
      {
        RefreshVideoLatency videolatency = {};

        if (XMLUtils::GetFloat(pRefreshVideoLatency, "rate", refresh))
        {
          videolatency.refreshmin = refresh - 0.01f;
          videolatency.refreshmax = refresh + 0.01f;
        }
        else if (XMLUtils::GetFloat(pRefreshVideoLatency, "min", refreshmin) &&
                 XMLUtils::GetFloat(pRefreshVideoLatency, "max", refreshmax))
        {
          videolatency.refreshmin = refreshmin;
          videolatency.refreshmax = refreshmax;
        }
        XMLUtils::GetFloat(pRefreshVideoLatency, "delay", videolatency.delay, -600.0f, 600.0f);
        XMLUtils::GetFloat(pRefreshVideoLatency, "hdrextradelay", videolatency.hdrextradelay,
                           -600.0f, 600.0f);

        if (videolatency.refreshmin > 0.0f && videolatency.refreshmax >= videolatency.refreshmin)
          m_videoRefreshLatency.push_back(videolatency);
        else
          CLog::Log(LOGWARNING,
                    "Ignoring malformed display latency <refresh> entry, min:{:f} max:{:f}",
                    videolatency.refreshmin, videolatency.refreshmax);

        pRefreshVideoLatency = pRefreshVideoLatency->NextSiblingElement("refresh");
      }

      // Get default global display latency values
      XMLUtils::GetFloat(pVideoLatency, "delay", m_videoDefaultLatency, -600.0f, 600.0f);
      XMLUtils::GetFloat(pVideoLatency, "hdrextradelay", m_videoDefaultHdrExtraLatency, -600.0f,
                         600.0f);
    }
  }

  pElement = pRootElement->FirstChildElement("games");
  if (pElement)
    XMLUtils::GetFloat(pElement, "pacingmargin", m_gamesPacingMarginMs, 0.0f, 10.0f);

  pElement = pRootElement->FirstChildElement("musiclibrary");
  if (pElement)
  {
    XMLUtils::GetInt(pElement, "recentlyaddeditems", m_iMusicLibraryRecentlyAddedItems, 1, INT_MAX);
    XMLUtils::GetBoolean(pElement, "prioritiseapetags", m_prioritiseAPEv2tags);
    XMLUtils::GetBoolean(pElement, "allitemsonbottom", m_bMusicLibraryAllItemsOnBottom);
    XMLUtils::GetBoolean(pElement, "cleanonupdate", m_bMusicLibraryCleanOnUpdate);
    XMLUtils::GetBoolean(pElement, "artistsortonupdate", m_bMusicLibraryArtistSortOnUpdate);
    XMLUtils::GetString(pElement, "albumformat", m_strMusicLibraryAlbumFormat);
    XMLUtils::GetString(pElement, "itemseparator", m_musicItemSeparator);
    XMLUtils::GetInt(pElement, "dateadded", m_iMusicLibraryDateAdded);
    XMLUtils::GetBoolean(pElement, "useisodates", m_bMusicLibraryUseISODates);
    XMLUtils::GetBoolean(pElement, "artistnavigatestosongs", m_bMusicLibraryArtistNavigatesToSongs);
    // Music artist name separators
    const TiXmlElement* separators = pElement->FirstChildElement("artistseparators");
    if (separators)
    {
      m_musicArtistSeparators.clear();
      const TiXmlNode* separator = separators->FirstChild("separator");
      while (separator)
      {
        if (separator->FirstChild())
          m_musicArtistSeparators.push_back(separator->FirstChild()->ValueStr());
        separator = separator->NextSibling("separator");
      }
    }
  }

  pElement = pRootElement->FirstChildElement("videolibrary");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "allitemsonbottom", m_bVideoLibraryAllItemsOnBottom);
    XMLUtils::GetInt(pElement, "recentlyaddeditems", m_iVideoLibraryRecentlyAddedItems, 1, INT_MAX);
    XMLUtils::GetBoolean(pElement, "cleanonupdate", m_bVideoLibraryCleanOnUpdate);
    XMLUtils::GetBoolean(pElement, "usefasthash", m_bVideoLibraryUseFastHash);
    XMLUtils::GetString(pElement, "itemseparator", m_videoItemSeparator);
    XMLUtils::GetBoolean(pElement, "importwatchedstate", m_bVideoLibraryImportWatchedState);
    XMLUtils::GetBoolean(pElement, "importresumepoint", m_bVideoLibraryImportResumePoint);
    XMLUtils::GetInt(pElement, "dateadded", m_iVideoLibraryDateAdded);
    XMLUtils::GetBoolean(pElement, "casesensitivelocalartmatch", m_caseSensitiveLocalArtMatch);
    XMLUtils::GetInt(pElement, "minimumepisodeplaylistduration", m_minimumEpisodePlaylistDuration);
    XMLUtils::GetBoolean(pElement, "disableepisoderanges", m_disableEpisodeRanges);
    XMLUtils::GetBoolean(pElement, "parseblurayprojectfile", m_parseBlurayProjectFile);
    XMLUtils::GetBoolean(pElement, "noremoteartwithlocalscraper", m_bNoRemoteArtWithLocalScraper);
    XMLUtils::GetBoolean(pElement, "ignorefoldernamesinarchives", m_ignoreFolderNamesInArchives);
  }

  pElement = pRootElement->FirstChildElement("videoscanner");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "ignoreerrors", m_bVideoScannerIgnoreErrors);

    // Adjust the builtin list with the advanced setting.
    if (const TiXmlElement* elem = pElement->FirstChildElement("metadatasources"); elem != nullptr)
      GetCustomExtensions(elem, m_metadataSourcesPriv);

    StringUtils::ToLower(m_metadataSourcesPriv);
  }

  // Backward-compatibility of ExternalPlayer config
  pElement = pRootElement->FirstChildElement("externalplayer");
  if (pElement)
  {
    CLog::Log(LOGWARNING, "External player configuration has been removed from advancedsettings.xml.  It can now be configured in userdata/playercorefactory.xml");
  }
  pElement = pRootElement->FirstChildElement("slideshow");
  if (pElement)
  {
    XMLUtils::GetFloat(pElement, "panamount", m_slideshowPanAmount, 0.0f, 20.0f);
    XMLUtils::GetFloat(pElement, "zoomamount", m_slideshowZoomAmount, 0.0f, 20.0f);
    XMLUtils::GetFloat(pElement, "blackbarcompensation", m_slideshowBlackBarCompensation, 0.0f, 50.0f);
  }

  pElement = pRootElement->FirstChildElement("network");
  if (pElement)
  {
    XMLUtils::GetInt(pElement, "curlclienttimeout", m_curlconnecttimeout, 1, 1000);
    XMLUtils::GetInt(pElement, "curllowspeedtime", m_curllowspeedtime, 1, 1000);
    XMLUtils::GetInt(pElement, "curlretries", m_curlretries, 0, 10);
    XMLUtils::GetInt(pElement, "curlkeepaliveinterval", m_curlKeepAliveInterval, 0, 300);
    XMLUtils::GetBoolean(pElement, "disableipv6", m_curlDisableIPV6);
    XMLUtils::GetBoolean(pElement, "disablehttp2", m_curlDisableHTTP2);
    XMLUtils::GetString(pElement, "catrustfile", m_caTrustFile);
    XMLUtils::GetUInt(pElement, "nfstimeout", m_nfsTimeout, 0, 3600);
    XMLUtils::GetInt(pElement, "nfsretries", m_nfsRetries, -1, 30);
    XMLUtils::GetUInt(pElement, "nfsmaxconnections", m_nfsMaxConnections, 1, 16);
    // a number, read as signed so that a negative one is taken as 1, else what an earlier file set
    if (std::string text; XMLUtils::GetString(pElement, "smbmaxconnections", text))
    {
      StringUtils::Trim(text);
      int connections = 0;
      const char* end = text.data() + text.size();
      if (const auto [last, error] = std::from_chars(text.data(), end, connections);
          error == std::errc() && last == end)
        m_smbMaxConnections = static_cast<uint32_t>(std::clamp(connections, 1, 16));
      else
        CLog::Log(LOGWARNING, "advancedsettings.xml: <smbmaxconnections> '{}' isn't a number",
                  text);
    }
  }

  pElement = pRootElement->FirstChildElement("jsonrpc");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "compactoutput", m_jsonOutputCompact);
    XMLUtils::GetUInt(pElement, "tcpport", m_jsonTcpPort);
  }

  pElement = pRootElement->FirstChildElement("samba");
  if (pElement)
  {
    XMLUtils::GetString(pElement,  "doscodepage",   m_sambadoscodepage);
    XMLUtils::GetInt(pElement, "clienttimeout", m_sambaclienttimeout, 5, 100);
    XMLUtils::GetBoolean(pElement, "statfiles", m_sambastatfiles);
  }

  pElement = pRootElement->FirstChildElement("httpdirectory");
  if (pElement)
    XMLUtils::GetBoolean(pElement, "statfilesize", m_bHTTPDirectoryStatFilesize);

  pElement = pRootElement->FirstChildElement("ftp");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "remotethumbs", m_bFTPThumbs);
  }

  pElement = pRootElement->FirstChildElement("loglevel");
  if (pElement)
  { // read the loglevel setting, so set the setting advanced to hide it in GUI
    // as altering it will do nothing - we don't write to advancedsettings.xml
    XMLUtils::GetInt(pRootElement, "loglevel", m_logLevelHint, LOG_LEVEL_NONE, LOG_LEVEL_MAX);
    const char* hide = pElement->Attribute("hide");
    if (!hide || StringUtils::CompareNoCase("false", hide, 5) != 0)
    {
      SettingPtr setting = CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(CSettings::SETTING_DEBUG_SHOWLOGINFO);
      if (setting)
        setting->SetVisible(false);
    }
    m_logLevel = std::max(m_logLevel, m_logLevelHint);
    CServiceBroker::GetLogging().SetLogLevel(m_logLevel);
  }

  XMLUtils::GetString(pRootElement, "cddbaddress", m_cddbAddress);
  XMLUtils::GetBoolean(pRootElement, "addsourceontop", m_addSourceOnTop);

  //airtunes + airplay
  XMLUtils::GetInt(pRootElement,     "airtunesport", m_airTunesPort);
  XMLUtils::GetInt(pRootElement,     "airplayport", m_airPlayPort);

  XMLUtils::GetBoolean(pRootElement, "handlemounting", m_handleMounting);
  XMLUtils::GetBoolean(pRootElement, "automountopticalmedia", m_autoMountOpticalMedia);

#if defined(TARGET_WINDOWS_DESKTOP)
  XMLUtils::GetBoolean(pRootElement, "minimizetotray", m_minimizeToTray);
#endif
#if defined(TARGET_DARWIN_OSX) || defined(TARGET_WINDOWS)
  XMLUtils::GetBoolean(pRootElement, "fullscreen", m_startFullScreen);
#endif
  XMLUtils::GetBoolean(pRootElement, "splash", m_splashImage);
  XMLUtils::GetBoolean(pRootElement, "showexitbutton", m_showExitButton);
  XMLUtils::GetBoolean(pRootElement, "canwindowed", m_canWindowed);

  XMLUtils::GetInt(pRootElement, "songinfoduration", m_songInfoDuration, 0, INT_MAX);
  XMLUtils::GetInt(pRootElement, "playlistretries", m_playlistRetries, -1, 5000);
  XMLUtils::GetInt(pRootElement, "playlisttimeout", m_playlistTimeout, 0, 5000);

  XMLUtils::GetBoolean(pRootElement,"glrectanglehack", m_GLRectangleHack);
  XMLUtils::GetInt(pRootElement,"skiploopfilter", m_iSkipLoopFilter, -16, 48);

  XMLUtils::GetBoolean(pRootElement,"virtualshares", m_bVirtualShares);
  XMLUtils::GetUInt(pRootElement, "packagefoldersize", m_addonPackageFolderSize);

  // EPG
  pElement = pRootElement->FirstChildElement("epg");
  if (pElement)
  {
    XMLUtils::GetInt(pElement, "updatecheckinterval", m_iEpgUpdateCheckInterval);
    XMLUtils::GetInt(pElement, "cleanupinterval", m_iEpgCleanupInterval);
    XMLUtils::GetInt(pElement, "activetagcheckinterval", m_iEpgActiveTagCheckInterval);
    XMLUtils::GetInt(pElement, "retryinterruptedupdateinterval", m_iEpgRetryInterruptedUpdateInterval);
    XMLUtils::GetInt(pElement, "updateemptytagsinterval", m_iEpgUpdateEmptyTagsInterval);
    XMLUtils::GetBoolean(pElement, "displayupdatepopup", m_bEpgDisplayUpdatePopup);
    XMLUtils::GetBoolean(pElement, "displayincrementalupdatepopup", m_bEpgDisplayIncrementalUpdatePopup);
  }

  // EDL commercial break handling
  pElement = pRootElement->FirstChildElement("edl");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "mergeshortcommbreaks", m_bEdlMergeShortCommBreaks);
    XMLUtils::GetBoolean(pElement, "displaycommbreaknotifications",
                         m_EdlDisplayCommbreakNotifications);
    XMLUtils::GetInt(pElement, "maxcommbreaklength", m_iEdlMaxCommBreakLength, 0, 10 * 60); // Between 0 and 10 minutes
    XMLUtils::GetInt(pElement, "mincommbreaklength", m_iEdlMinCommBreakLength, 0, 5 * 60);  // Between 0 and 5 minutes
    XMLUtils::GetInt(pElement, "maxcommbreakgap", m_iEdlMaxCommBreakGap, 0, 5 * 60);        // Between 0 and 5 minutes.
    XMLUtils::GetInt(pElement, "maxstartgap", m_iEdlMaxStartGap, 0, 10 * 60);               // Between 0 and 10 minutes
    XMLUtils::GetInt(pElement, "commbreakautowait", m_iEdlCommBreakAutowait, -60, 60);        // Between -60 and 60 seconds
    XMLUtils::GetInt(pElement, "commbreakautowind", m_iEdlCommBreakAutowind, -60, 60);        // Between -60 and 60 seconds
  }

  // picture exclude regexps
  const TiXmlElement* pPictureExcludes = pRootElement->FirstChildElement("pictureexcludes");
  if (pPictureExcludes)
    GetCustomRegexps(pPictureExcludes, m_pictureExcludeFromListingRegExps);

  // picture extensions
  const TiXmlElement* pExts = pRootElement->FirstChildElement("pictureextensions");
  if (pExts)
    GetCustomExtensions(pExts, m_pictureExtensions);

  // music extensions
  pExts = pRootElement->FirstChildElement("musicextensions");
  if (pExts)
    GetCustomExtensions(pExts, m_musicExtensions);

  // video extensions
  pExts = pRootElement->FirstChildElement("videoextensions");
  if (pExts)
    GetCustomExtensions(pExts, m_videoExtensions);

  // stub extensions
  pExts = pRootElement->FirstChildElement("discstubextensions");
  if (pExts)
    GetCustomExtensions(pExts, m_discStubExtensions);

  KODI::LANGUAGE::CLanguage::Tokens sortTokens;
  LoadSortTokens(pRootElement->FirstChild("sorttokens"), sortTokens);
  KODI::LANGUAGE::CLanguage::GetInstance().DeclareSortTokens(std::move(sortTokens));

  std::string tmp;

  LoadLanguageCodes(pRootElement->FirstChildElement("languagecodes"));

  // trailer matching regexps
  const TiXmlElement* pTrailerMatching = pRootElement->FirstChildElement("trailermatching");
  if (pTrailerMatching)
    GetCustomRegexps(pTrailerMatching, m_trailerMatchRegExps);

  //everything that's a trailer is not a movie
  m_moviesExcludeFromScanRegExps.insert(m_moviesExcludeFromScanRegExps.end(),
                                        m_trailerMatchRegExps.begin(),
                                        m_trailerMatchRegExps.end());

  // video stacking regexps
  const TiXmlElement* videoStacking = pRootElement->FirstChildElement("moviestacking");
  if (videoStacking)
  {
    GetCustomRegexps(videoStacking, m_videoStackStrings);
    m_videoStackRegExps = CompileRegexes(m_videoStackStrings);
    std::erase_if(m_videoStackRegExps, std::not_fn(ValidateVideoStackRegex));
  }

  // folder stacking regexps
  const TiXmlElement* folderStacking = pRootElement->FirstChildElement("folderstacking");
  if (folderStacking)
  {
    GetCustomRegexps(folderStacking, m_folderStackStrings);
    m_folderStackRegExps = CompileRegexes(m_folderStackStrings);
  }

  //tv stacking regexps
  const TiXmlElement* pTVStacking = pRootElement->FirstChildElement("tvshowmatching");
  if (pTVStacking)
    GetCustomTVRegexps(pTVStacking, m_tvshowEnumRegExps);

  //tv multipart enumeration regexp
  XMLUtils::GetString(pRootElement, "tvmultipartmatching", m_tvshowMultiPartEnumRegExp);

  // path substitutions
  const TiXmlElement* pPathSubstitution = pRootElement->FirstChildElement("pathsubstitution");
  if (pPathSubstitution)
  {
    m_pathSubstitutions.clear();
    CLog::Log(LOGDEBUG,"Configuring path substitutions");
    const TiXmlNode* pSubstitute = pPathSubstitution->FirstChildElement("substitute");
    while (pSubstitute)
    {
      std::string strFrom, strTo;
      const TiXmlNode* pFrom = pSubstitute->FirstChild("from");
      if (pFrom && !pFrom->NoChildren())
        strFrom = CSpecialProtocol::TranslatePath(pFrom->FirstChild()->Value()).c_str();
      const TiXmlNode* pTo = pSubstitute->FirstChild("to");
      if (pTo && !pTo->NoChildren())
        strTo = pTo->FirstChild()->Value();

      if (!strFrom.empty() && !strTo.empty())
      {
        CLog::Log(LOGDEBUG,"  Registering substitution pair:");
        CLog::Log(LOGDEBUG, "    From: [{}]", CURL::GetRedacted(strFrom));
        CLog::Log(LOGDEBUG, "    To:   [{}]", CURL::GetRedacted(strTo));
        m_pathSubstitutions.emplace_back(strFrom, strTo);
      }
      else
      {
        // error message about missing tag
        if (strFrom.empty())
          CLog::Log(LOGERROR,"  Missing <from> tag");
        else
          CLog::Log(LOGERROR,"  Missing <to> tag");
      }

      // get next one
      pSubstitute = pSubstitute->NextSiblingElement("substitute");
    }
  }

  XMLUtils::GetInt(pRootElement, "remotedelay", m_remoteDelay, 0, 20);
  XMLUtils::GetBoolean(pRootElement, "scanirserver", m_bScanIRServer);

  XMLUtils::GetUInt(pRootElement, "fanartres", m_fanartRes, 0, 9999);
  XMLUtils::GetUInt(pRootElement, "imageres", m_imageRes, 0, 9999);
  if (XMLUtils::GetString(pRootElement, "imagescalingalgorithm", tmp))
    m_imageScalingAlgorithm = CPictureScalingAlgorithm::FromString(tmp);
  XMLUtils::GetUInt(pRootElement, "imagequalityjpeg", m_imageQualityJpeg, 0, 21);
  XMLUtils::GetBoolean(pRootElement, "playlistasfolders", m_playlistAsFolders);
  XMLUtils::GetBoolean(pRootElement, "uselocalecollation", m_useLocaleCollation);
  XMLUtils::GetBoolean(pRootElement, "detectasudf", m_detectAsUdf);

  // music thumbs
  const TiXmlElement* pThumbs = pRootElement->FirstChildElement("musicthumbs");
  if (pThumbs)
    GetCustomExtensions(pThumbs,m_musicThumbs);

  // show art for shoutcast v2 streams (set to false for devices with limited storage)
  XMLUtils::GetBoolean(pRootElement, "shoutcastart", m_bShoutcastArt);
  // music filename->tag filters
  const TiXmlElement* filters = pRootElement->FirstChildElement("musicfilenamefilters");
  if (filters)
  {
    const TiXmlNode* filter = filters->FirstChild("filter");
    while (filter)
    {
      if (filter->FirstChild())
        m_musicTagsFromFileFilters.push_back(filter->FirstChild()->ValueStr());
      filter = filter->NextSibling("filter");
    }
  }

  const TiXmlElement* pHostEntries = pRootElement->FirstChildElement("hosts");
  if (pHostEntries)
  {
    const TiXmlElement* element = pHostEntries->FirstChildElement("entry");
    while(element)
    {
      if(!element->NoChildren())
      {
        std::string name  = XMLUtils::GetAttribute(element, "name");
        std::string value = element->FirstChild()->ValueStr();
        if (!name.empty())
          CServiceBroker::GetDNSNameCache()->AddPermanent(name, value);
      }
      element = element->NextSiblingElement("entry");
    }
  }

  XMLUtils::GetString(pRootElement, "cputempcommand", m_cpuTempCmd);
  XMLUtils::GetString(pRootElement, "gputempcommand", m_gpuTempCmd);

  const TiXmlElement* pPowerManagement = pRootElement->FirstChildElement("powermanagement");
  if (pPowerManagement)
  {
    XMLUtils::GetString(pPowerManagement, "powerdown", m_powerdownCommand);
    XMLUtils::GetString(pPowerManagement, "reboot", m_rebootCommand);
    XMLUtils::GetString(pPowerManagement, "suspend", m_suspendCommand);
    XMLUtils::GetString(pPowerManagement, "hibernate", m_hibernateCommand);
  }

  XMLUtils::GetBoolean(pRootElement, "alwaysontop", m_alwaysOnTop);

  const TiXmlElement* pPVR = pRootElement->FirstChildElement("pvr");
  if (pPVR)
  {
    XMLUtils::GetInt(pPVR, "timecorrection", m_iPVRTimeCorrection, 0, 1440);
    XMLUtils::GetInt(pPVR, "infotoggleinterval", m_iPVRInfoToggleInterval, 0, 30000);
    XMLUtils::GetBoolean(pPVR, "channeliconsautoscan", m_bPVRChannelIconsAutoScan);
    XMLUtils::GetBoolean(pPVR, "autoscaniconsuserset", m_bPVRAutoScanIconsUserSet);
    XMLUtils::GetUInt(pPVR, "numericchannelswitchtimeout", m_iPVRNumericChannelSwitchTimeout, 50,
                      60000);
    XMLUtils::GetInt(pPVR, "timeshiftthreshold", m_iPVRTimeshiftThreshold, 0, 60);
    XMLUtils::GetBoolean(pPVR, "timeshiftsimpleosd", m_bPVRTimeshiftSimpleOSD);
    const TiXmlElement* pSortDecription = pPVR->FirstChildElement("pvrrecordings");
    if (pSortDecription)
    {
      static constexpr CSet validSortMethods{SortBy::LABEL,          SortBy::DATE,
                                             SortBy::SIZE,           SortBy::FILE,
                                             SortBy::EPISODE_NUMBER, SortBy::PROVIDER};
      std::string smString;
      XMLUtils::GetString(pSortDecription, "sortmethod", smString);
      const auto sortMethod = SortUtils::SortMethodFromString(smString);
      if (validSortMethods.contains(sortMethod))
      {
        std::string soString;
        if (XMLUtils::GetString(pSortDecription, "sortorder", soString))
        {
          m_PVRDefaultSortOrder.sortBy = sortMethod;
          m_PVRDefaultSortOrder.sortOrder = SortUtils::SortOrderFromString(soString);
        }
      }
    }
  }

  if (const TiXmlElement* dbElement = pRootElement->FirstChildElement("videodatabase");
      dbElement != nullptr)
  {
    CLog::Log(LOGWARNING, "VIDEO database configuration is experimental.");
    ParseDatabaseSettings(dbElement, m_databaseVideo);
  }

  if (const TiXmlElement* dbElement = pRootElement->FirstChildElement("musicdatabase");
      dbElement != nullptr)
    ParseDatabaseSettings(dbElement, m_databaseMusic);

  if (const TiXmlElement* dbElement = pRootElement->FirstChildElement("tvdatabase");
      dbElement != nullptr)
    ParseDatabaseSettings(dbElement, m_databaseTV);

  if (const TiXmlElement* dbElement = pRootElement->FirstChildElement("epgdatabase");
      dbElement != nullptr)
    ParseDatabaseSettings(dbElement, m_databaseEpg);

  XMLUtils::GetBoolean(pRootElement, "enablemultimediakeys", m_enableMultimediaKeys);

  pElement = pRootElement->FirstChildElement("gui");
  if (pElement)
  {
    XMLUtils::GetBoolean(pElement, "visualizedirtyregions", m_guiVisualizeDirtyRegions);
    XMLUtils::GetInt(pElement, "algorithmdirtyregions",     m_guiAlgorithmDirtyRegions);
    XMLUtils::GetBoolean(pElement, "smartredraw", m_guiSmartRedraw);
    XMLUtils::GetInt(pElement, "anisotropicfiltering", m_guiAnisotropicFiltering);
    XMLUtils::GetBoolean(pElement, "fronttobackrendering", m_guiFrontToBackRendering);
    XMLUtils::GetBoolean(pElement, "geometryclear", m_guiGeometryClear);
    XMLUtils::GetBoolean(pElement, "asynctextureupload", m_guiAsyncTextureUpload);
    XMLUtils::GetBoolean(pElement, "transparentvideolayout", m_guiVideoLayoutTransparent);
  }

  std::string seekSteps;
  XMLUtils::GetString(pRootElement, "seeksteps", seekSteps);
  if (!seekSteps.empty())
  {
    m_seekSteps.clear();
    const auto steps = StringUtils::Split(seekSteps, ',');
    try
    {
      std::ranges::transform(steps, std::back_inserter(m_seekSteps),
                             [](const auto& step) { return std::stoi(step); });
    }
    catch (const std::exception& e)
    {
      CLog::Log(LOGERROR, R"(Error parsing seeksteps (="{}"): {}\n Clearing all values)", seekSteps,
                e.what());
      m_seekSteps.clear();
    }
  }

  XMLUtils::GetBoolean(pRootElement, "opengldebugging", m_openGlDebugging);

  // load in the settings overrides
  CServiceBroker::GetSettingsComponent()->GetSettings()->LoadHidden(pRootElement);
}

void CAdvancedSettings::Clear()
{
  m_videoCleanStringRegExps.clear();
  m_moviesExcludeFromScanRegExps.clear();
  m_tvshowExcludeFromScanRegExps.clear();
  m_videoExcludeFromListingRegExps.clear();
  m_videoStackRegExps.clear();
  m_folderStackRegExps.clear();
  m_allExcludeFromScanRegExps.clear();
  m_audioExcludeFromScanRegExps.clear();
  m_audioExcludeFromListingRegExps.clear();
  m_pictureExcludeFromListingRegExps.clear();

  m_pictureExtensions.clear();
  m_musicExtensions.clear();
  m_videoExtensions.clear();
  m_discStubExtensions.clear();

  m_userAgent.clear();
}

void CAdvancedSettings::GetCustomTVRegexps(const TiXmlElement* pRootElement,
                                           SETTINGS_TVSHOWLIST& settings)
{
  const TiXmlElement* pElement = pRootElement;
  while (pElement)
  {
    int iAction = 0; // overwrite
    // for backward compatibility
    const char* szAppend = pElement->Attribute("append");
    if (szAppend && StringUtils::CompareNoCase(szAppend, "yes") == 0)
      iAction = 1;
    // action takes precedence if both attributes exist
    const char* szAction = pElement->Attribute("action");
    if (szAction)
    {
      iAction = 0; // overwrite
      if (StringUtils::CompareNoCase(szAction, "append") == 0)
        iAction = 1; // append
      else if (StringUtils::CompareNoCase(szAction, "prepend") == 0)
        iAction = 2; // prepend
    }
    if (iAction == 0)
      settings.clear();
    const TiXmlNode* pRegExp = pElement->FirstChild("regexp");
    int i = 0;
    while (pRegExp)
    {
      if (pRegExp->FirstChild())
      {
        bool bByDate = false;
        bool byTitle = false;
        int iDefaultSeason = 1;
        if (pRegExp->ToElement())
        {
          std::string byDate = XMLUtils::GetAttribute(pRegExp->ToElement(), "bydate");
          if (byDate == "true")
          {
            bByDate = true;
          }
          std::string byTitleAttr = XMLUtils::GetAttribute(pRegExp->ToElement(), "bytitle");
          byTitle = (byTitleAttr == "true");
          std::string defaultSeason = XMLUtils::GetAttribute(pRegExp->ToElement(), "defaultseason");
          if(!defaultSeason.empty())
          {
            iDefaultSeason = atoi(defaultSeason.c_str());
          }
        }
        std::string regExp = pRegExp->FirstChild()->Value();
        if (iAction == 2)
        {
          settings.insert(settings.begin() + i, 1,
                          TVShowRegexp(bByDate, regExp, iDefaultSeason, byTitle));
          ++i;
        }
        else
        {
          settings.emplace_back(bByDate, regExp, iDefaultSeason, byTitle);
        }
      }
      pRegExp = pRegExp->NextSibling("regexp");
    }

    pElement = pElement->NextSiblingElement(pRootElement->Value());
  }
}

void CAdvancedSettings::GetCustomRegexps(const TiXmlElement* pRootElement,
                                         std::vector<std::string>& settings)
{
  const TiXmlElement* pElement = pRootElement;
  while (pElement)
  {
    int iAction = 0; // overwrite
    // for backward compatibility
    const char* szAppend = pElement->Attribute("append");
    if (szAppend && StringUtils::CompareNoCase(szAppend, "yes") == 0)
      iAction = 1;
    // action takes precedence if both attributes exist
    const char* szAction = pElement->Attribute("action");
    if (szAction)
    {
      iAction = 0; // overwrite
      if (StringUtils::CompareNoCase(szAction, "append") == 0)
        iAction = 1; // append
      else if (StringUtils::CompareNoCase(szAction, "prepend") == 0)
        iAction = 2; // prepend
    }
    if (iAction == 0)
      settings.clear();
    const TiXmlNode* pRegExp = pElement->FirstChild("regexp");
    int i = 0;
    while (pRegExp)
    {
      if (pRegExp->FirstChild())
      {
        std::string regExp = pRegExp->FirstChild()->Value();
        if (iAction == 2)
        {
          settings.insert(settings.begin() + i, 1, regExp);
          ++i;
        }
        else
          settings.push_back(regExp);
      }
      pRegExp = pRegExp->NextSibling("regexp");
    }

    pElement = pElement->NextSiblingElement(pRootElement->Value());
  }
}

void CAdvancedSettings::GetCustomExtensions(const TiXmlElement* pRootElement,
                                            std::string& extensions)
{
  std::string extraExtensions;
  if (XMLUtils::GetString(pRootElement, "add", extraExtensions) && !extraExtensions.empty())
    extensions += "|" + extraExtensions;
  if (XMLUtils::GetString(pRootElement, "remove", extraExtensions) && !extraExtensions.empty())
  {
    std::vector<std::string> exts = StringUtils::Split(extraExtensions, '|');
    for (const auto& ext : exts)
    {
      size_t iPos = extensions.find(ext);
      if (iPos != std::string::npos)
        extensions.erase(iPos, ext.size() + 1);
    }
  }
}

void CAdvancedSettings::AddSettingsFile(const std::string &filename)
{
  m_settingsFiles.push_back(filename);
}

float CAdvancedSettings::GetLatencyTweak(float refreshrate, bool isHDREnabled) const
{
  float delay{};
  const auto& latency = std::ranges::find_if(
      m_videoRefreshLatency, [refreshrate](const auto& param)
      { return refreshrate >= param.refreshmin && refreshrate <= param.refreshmax; });

  if (latency != m_videoRefreshLatency.cend()) //refresh rate specific setting is found
  {
    delay = latency->delay == 0.0f ? m_videoDefaultLatency : latency->delay;
    if (isHDREnabled)
      delay +=
          latency->hdrextradelay == 0.0f ? m_videoDefaultHdrExtraLatency : latency->hdrextradelay;
  }
  else //apply default delay settings
  {
    delay = isHDREnabled ? m_videoDefaultLatency + m_videoDefaultHdrExtraLatency
                         : m_videoDefaultLatency;
  }
  return delay; // in milliseconds
}

void CAdvancedSettings::SetDebugMode(bool debug)
{
  if (debug)
  {
    int level = std::max(m_logLevelHint, LOG_LEVEL_DEBUG_FREEMEM);
    m_logLevel = level;
    CServiceBroker::GetLogging().SetLogLevel(level);
    CLog::Log(LOGINFO, "Enabled debug logging due to GUI setting. Level {}.", level);
  }
  else
  {
    int level = std::min(m_logLevelHint, LOG_LEVEL_DEBUG/*LOG_LEVEL_NORMAL*/);
    CLog::Log(LOGINFO, "Disabled debug logging due to GUI setting. Level {}.", level);
    m_logLevel = level;
    CServiceBroker::GetLogging().SetLogLevel(level);
  }
}

void CAdvancedSettings::SetExtraArtwork(const TiXmlElement* arttypes,
                                        std::vector<std::string>& artworkMap) const
{
  if (!arttypes)
    return;
  artworkMap.clear();
  const TiXmlNode* arttype = arttypes->FirstChild("arttype");
  while (arttype)
  {
    if (arttype->FirstChild())
      artworkMap.push_back(arttype->FirstChild()->ValueStr());
    arttype = arttype->NextSibling("arttype");
  }
}
