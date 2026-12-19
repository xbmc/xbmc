/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoTag.h"

#include "ServiceBroker.h"
#include "imagefiles/ImageFileURL.h"
#include "language/LanguageTag.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Archive.h"
#include "utils/StreamUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "video/VideoManagerTypes.h"
#include "video/geometry/GeometryPublication.h"
#include "video/geometry/GeometrySettings.h"

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace NFO_ROOT = KODI::VIDEO::NFO_ROOT;

namespace
{
// Unlike atof, do not interpret malformed positions as a bookmark at the beginning.
bool ReadEpisodeBookmarkPosition(const TiXmlElement* element, double& position)
{
  if (!element || !element->GetText())
    return false;

  std::istringstream text{element->GetText()};
  text.imbue(std::locale::classic());
  double parsed{};
  if (!(text >> parsed) || !(text >> std::ws).eof() || !std::isfinite(parsed) || parsed < 0.0)
    return false;

  position = parsed;
  return true;
}

/*!
 * \brief Read the <language> of one stream in an NFO.
 * \note Text naming no language is read as und, as it is from a container. The warning is the
 *       only way the author learns that, and how to declare a language Kodi does not know.
 * \param value The text of the element.
 * \param streamType The kind of stream it describes, for the warning.
 * \return The language.
 */
KODI::LANGUAGE::CLanguageTag LanguageFromNfo(const std::string& value, std::string_view streamType)
{
  std::string text{value};
  if (StringUtils::Trim(text).empty())
    return {};

  if (const auto language = KODI::LANGUAGE::CLanguageTag::TryParse(text); language.has_value())
    return *language;

  CLog::Log(LOGWARNING, "CVideoInfoTag: {} stream: '{}' names no language and is read as und",
            streamType, value);
  return KODI::LANGUAGE::CLanguageTag::Undetermined();
}

/*!
 * \brief Read the <flags> block of one <audio> or <subtitle> stream in an NFO.
 * \param nodeDetail The stream element to read from.
 * \return The flags named by its <flag> children. FLAG_NONE if there is no <flags> block.
 */
StreamFlags ParseStreamFlags(const TiXmlNode* nodeDetail)
{
  int flags{StreamFlags::FLAG_NONE};

  const TiXmlNode* nodeFlags{nodeDetail->FirstChild("flags")};
  if (nodeFlags)
  {
    const TiXmlNode* nodeFlag{nullptr};
    while ((nodeFlag = nodeFlags->IterateChildren("flag", nodeFlag)))
    {
      if (nodeFlag->FirstChild())
        flags |= CStreamDetails::StreamFlagFromName(nodeFlag->FirstChild()->ValueStr());
    }
  }

  return static_cast<StreamFlags>(flags);
}
} // unnamed namespace

void CVideoInfoTag::Reset()
{
  m_director.clear();
  m_writingCredits.clear();
  m_genre.clear();
  m_country.clear();
  m_strTagLine.clear();
  m_strPlotOutline.clear();
  m_strPlot.clear();
  m_strPictureURL.Clear();
  m_strTitle.clear();
  m_strShowTitle.clear();
  m_strOriginalTitle.clear();
  m_originalLanguage = {};
  m_strSortTitle.clear();
  m_cast.clear();
  m_set.Reset();
  m_tags.clear();
  m_assetInfo.Clear();
  m_hasVideoVersions = false;
  m_hasVideoExtras = false;
  m_isDefaultVideoVersion = false;
  m_strFile.clear();
  m_strPath.clear();
  m_strMPAARating.clear();
  m_strFileNameAndPath.clear();
  m_premiered.Reset();
  m_bHasPremiered = false;
  m_strStatus.clear();
  m_strProductionCode.clear();
  m_firstAired.Reset();
  m_studio.clear();
  m_strAlbum.clear();
  m_artist.clear();
  m_strTrailer.clear();
  m_iTop250 = 0;
  m_year = -1;
  m_iSeason = -1;
  m_iEpisode = -1;
  m_iIdUniqueID = -1;
  m_uniqueIDs.clear();
  m_strDefaultUniqueID = KODI::VIDEO::UNIQUE_ID::UNKNOWN;
  m_iSpecialSortSeason = -1;
  m_iSpecialSortEpisode = -1;
  m_strDefaultRating = "default";
  m_iIdRating = -1;
  m_ratings.clear();
  m_iUserRating = 0;
  m_iDbId = -1;
  m_iFileId = -1;
  m_iBookmarkId = -1;
  m_iTrack = -1;
  m_fanart.m_xml.clear();
  m_duration = 0;
  m_lastPlayed.Reset();
  m_showLink.clear();
  m_seasons.clear();
  m_streamDetails.Reset();
  m_contentGeometry.Set({});
  m_playCount = PLAYCOUNT_NOT_SET;
  m_EpBookmark.Reset();
  m_EpBookmark.timeInSeconds = -1.0;
  m_EpBookmark.type = CBookmark::EPISODE;
  m_basePath.clear();
  m_parentPathID = -1;
  m_resumePoint.Reset();
  m_resumePoint.type = CBookmark::RESUME;
  m_iIdShow = -1;
  m_iIdSeason = -1;
  m_dateAdded.Reset();
  m_type.clear();
  m_relevance = -1;
  m_parsedDetails = 0;
  m_coverArt.clear();
}

bool CVideoInfoTag::Save(tinyxml2::XMLNode* node,
                         const std::string& tag,
                         bool savePathInfo,
                         const tinyxml2::XMLElement* additionalNode)
{
  if (!node) return false;

  tinyxml2::XMLDocument* document = node->GetDocument();

  // we start with a <tag> tag
  tinyxml2::XMLElement* movieElement = document->NewElement(tag.c_str());
  if (tag == NFO_ROOT::MOVIE || tag == NFO_ROOT::TV_SHOW || tag == NFO_ROOT::EPISODE ||
      tag == NFO_ROOT::MUSIC_VIDEO)
    movieElement->SetAttribute("version", 0);
  tinyxml2::XMLNode* movie = node->InsertEndChild(movieElement);

  if (!movie) return false;

  XMLUtils::SetString(movie, "title", m_strTitle);
  if (!m_strOriginalTitle.empty())
    XMLUtils::SetString(movie, "originaltitle", m_strOriginalTitle);
  if (!m_strShowTitle.empty())
    XMLUtils::SetString(movie, "showtitle", m_strShowTitle);
  if (!m_strSortTitle.empty())
    XMLUtils::SetString(movie, "sorttitle", m_strSortTitle);
  if (!m_ratings.empty())
  {
    tinyxml2::XMLElement* ratings = document->NewElement("ratings");
    for (const auto& [name, value] : m_ratings)
    {
      tinyxml2::XMLElement* rating = document->NewElement("rating");
      rating->SetAttribute("name", name.c_str());
      XMLUtils::SetFloat(rating, "value", value.rating);
      XMLUtils::SetInt(rating, "votes", value.votes);
      rating->SetAttribute("max", 10);
      if (name == m_strDefaultRating)
        rating->SetAttribute("default", "true");
      ratings->InsertEndChild(rating);
    }
    movie->InsertEndChild(ratings);
  }
  XMLUtils::SetInt(movie, "userrating", m_iUserRating);

  if (HasEpisodeBookmark())
  {
    tinyxml2::XMLElement* epbookmark = document->NewElement("episodebookmark");
    XMLUtils::SetDouble(epbookmark, "position", m_EpBookmark.timeInSeconds);
    if (m_EpBookmark.totalTimeInSeconds > 0)
      XMLUtils::SetDouble(epbookmark, "total", m_EpBookmark.totalTimeInSeconds);
    if (!m_EpBookmark.playerState.empty())
    {
      tinyxml2::XMLElement* playerstate = document->NewElement("playerstate");
      CXBMCTinyXML2 doc;
      doc.Parse(m_EpBookmark.playerState, "");
      if (doc.RootElement())
        playerstate->InsertEndChild(doc.RootElement()->DeepClone(document));
      epbookmark->InsertEndChild(playerstate);
    }
    movie->InsertEndChild(epbookmark);
  }

  XMLUtils::SetInt(movie, "top250", m_iTop250);
  if (tag == NFO_ROOT::EPISODE || tag == NFO_ROOT::TV_SHOW)
  {
    XMLUtils::SetInt(movie, "season", m_iSeason);
    XMLUtils::SetInt(movie, "episode", m_iEpisode);
    XMLUtils::SetInt(movie, "displayseason",m_iSpecialSortSeason);
    XMLUtils::SetInt(movie, "displayepisode",m_iSpecialSortEpisode);
  }
  if (tag == NFO_ROOT::MUSIC_VIDEO)
  {
    XMLUtils::SetInt(movie, "track", m_iTrack);
    XMLUtils::SetString(movie, "album", m_strAlbum);
  }
  XMLUtils::SetString(movie, "outline", m_strPlotOutline);
  XMLUtils::SetString(movie, "plot", m_strPlot);
  XMLUtils::SetString(movie, "tagline", m_strTagLine);
  // The stream duration is saved in <fileinfo>, so don't let it replace the scraped runtime
  if (const unsigned int runtime{(GetStaticDuration() + 30) / 60}; runtime > 0)
    XMLUtils::SetInt(movie, "runtime", runtime);
  if (m_strPictureURL.HasData())
  {
    CXBMCTinyXML2 doc;
    doc.Parse(m_strPictureURL.GetData(), "");
    const tinyxml2::XMLElement* thumb = doc.FirstChildElement("thumb");
    while (thumb)
    {
      movie->InsertEndChild(thumb->DeepClone(document));
      thumb = thumb->NextSiblingElement("thumb");
    }
  }
  if (!m_fanart.m_xml.empty())
  {
    CXBMCTinyXML2 doc;
    doc.Parse(m_fanart.m_xml, "");
    if (doc.RootElement())
      movie->InsertEndChild(doc.RootElement()->DeepClone(document));
  }
  XMLUtils::SetString(movie, "mpaa", m_strMPAARating);
  XMLUtils::SetInt(movie, "playcount", GetPlayCount());
  XMLUtils::SetDate(movie, "lastplayed", m_lastPlayed);
  if (savePathInfo)
  {
    XMLUtils::SetString(movie, "file", m_strFile);
    XMLUtils::SetString(movie, "path", m_strPath);
    XMLUtils::SetString(movie, "filenameandpath", m_strFileNameAndPath);
    XMLUtils::SetString(movie, "basepath", m_basePath);
  }
  if (URIUtils::IsBlurayPath(m_strFileNameAndPath))
  {
    const int playlist{URIUtils::GetBlurayPlaylistFromPath(m_strFileNameAndPath)};
    if (playlist != -1)
      XMLUtils::SetInt(movie, "playlist", playlist);
  }
  if (!m_strEpisodeGuide.empty())
  {
    CXBMCTinyXML2 doc;
    doc.Parse(m_strEpisodeGuide, "");
    if (doc.RootElement())
      movie->InsertEndChild(doc.RootElement()->DeepClone(document));
    else
      XMLUtils::SetString(movie, "episodeguide", m_strEpisodeGuide);
  }

  XMLUtils::SetString(movie, "id", GetUniqueID());
  for (const auto& [type, value] : m_uniqueIDs)
  {
    tinyxml2::XMLElement* uniqueID = document->NewElement("uniqueid");
    uniqueID->SetAttribute("type", type.c_str());
    if (type == m_strDefaultUniqueID)
      uniqueID->SetAttribute("default", "true");
    uniqueID->InsertEndChild(document->NewText(value.c_str()));

    movie->InsertEndChild(uniqueID);
  }
  XMLUtils::SetStringArray(movie, "genre", m_genre);
  XMLUtils::SetStringArray(movie, "country", m_country);
  if (m_set.HasTitle())
  {
    tinyxml2::XMLElement* set = document->NewElement("set");
    // Original title used here (in the movie nfo), as the user defined title will be derived from the MSIF set.nfo
    // This is to ensure that if the movie nfo is used independently then the set name still matches the one from the scraper source
    XMLUtils::SetString(set, "name",
                        m_set.HasOriginalTitle() ? m_set.GetOriginalTitle() : m_set.GetTitle());
    if (m_set.HasOverview())
      XMLUtils::SetString(set, "overview", m_set.GetOverview());
    movie->InsertEndChild(set);
  }
  XMLUtils::SetStringArray(movie, "tag", m_tags);
  m_assetInfo.Save(movie);
  XMLUtils::SetBoolean(movie, "hasvideoversions", m_hasVideoVersions);
  XMLUtils::SetBoolean(movie, "hasvideoextras", m_hasVideoExtras);
  XMLUtils::SetBoolean(movie, "isdefaultvideoversion", m_isDefaultVideoVersion);
  XMLUtils::SetStringArray(movie, "credits", m_writingCredits);
  XMLUtils::SetStringArray(movie, "director", m_director);
  if (HasPremiered())
    XMLUtils::SetDate(movie, "premiered", m_premiered);
  if (HasYear())
    XMLUtils::SetInt(movie, "year", GetYear());
  XMLUtils::SetString(movie, "status", m_strStatus);
  XMLUtils::SetString(movie, "code", m_strProductionCode);
  XMLUtils::SetDate(movie, "aired", m_firstAired);
  XMLUtils::SetStringArray(movie, "studio", m_studio);
  XMLUtils::SetString(movie, "trailer", m_strTrailer);

  if (m_streamDetails.HasItems())
  {
    // it goes fileinfo/streamdetails/[video|audio|subtitle]
    tinyxml2::XMLElement* fileinfo = document->NewElement("fileinfo");
    tinyxml2::XMLElement* streamdetails = document->NewElement("streamdetails");
    for (int iStream=1; iStream<=m_streamDetails.GetVideoStreamCount(); iStream++)
    {
      tinyxml2::XMLElement* stream = document->NewElement("video");
      XMLUtils::SetString(stream, "codec", m_streamDetails.GetVideoCodec(iStream));
      XMLUtils::SetFloat(stream, "aspect", m_streamDetails.GetVideoAspect(iStream));
      XMLUtils::SetInt(stream, "width", m_streamDetails.GetVideoWidth(iStream));
      XMLUtils::SetInt(stream, "height", m_streamDetails.GetVideoHeight(iStream));
      XMLUtils::SetInt(stream, "durationinseconds", m_streamDetails.GetVideoDuration(iStream));
      XMLUtils::SetString(stream, "stereomode", m_streamDetails.GetStereoMode(iStream));
      XMLUtils::SetString(stream, "language", m_streamDetails.GetVideoLanguage(iStream).ToString());
      XMLUtils::SetString(stream, "hdrtype", m_streamDetails.GetVideoHdrType(iStream));
      XMLUtils::SetString(stream, "hdrdetail", m_streamDetails.GetVideoHdrDetail(iStream));
      streamdetails->InsertEndChild(stream);
    }
    for (int iStream=1; iStream<=m_streamDetails.GetAudioStreamCount(); iStream++)
    {
      tinyxml2::XMLElement* stream = document->NewElement("audio");
      XMLUtils::SetString(stream, "codec", m_streamDetails.GetAudioCodec(iStream));
      XMLUtils::SetString(stream, "language", m_streamDetails.GetAudioLanguage(iStream).ToString());
      XMLUtils::SetInt(stream, "channels", m_streamDetails.GetAudioChannels(iStream));
      if (m_streamDetails.GetVersion(CStreamDetail::AUDIO, iStream) >=
          CStreamDetail::STREAM_DETAILS_VERSION_FLAGS)
      {
        tinyxml2::XMLElement* flags = document->NewElement("flags");
        XMLUtils::SetStringArray(
            flags, "flag",
            CStreamDetails::StreamFlagsToNames(m_streamDetails.GetAudioFlags(iStream)));
        stream->InsertEndChild(flags);
      }
      streamdetails->InsertEndChild(stream);
    }
    for (int iStream=1; iStream<=m_streamDetails.GetSubtitleStreamCount(); iStream++)
    {
      tinyxml2::XMLElement* stream = document->NewElement("subtitle");
      XMLUtils::SetString(stream, "language",
                          m_streamDetails.GetSubtitleLanguage(iStream).ToString());
      if (m_streamDetails.GetVersion(CStreamDetail::SUBTITLE, iStream) >=
          CStreamDetail::STREAM_DETAILS_VERSION_FLAGS)
      {
        tinyxml2::XMLElement* flags = document->NewElement("flags");
        XMLUtils::SetStringArray(
            flags, "flag",
            CStreamDetails::StreamFlagsToNames(m_streamDetails.GetSubtitleFlags(iStream)));
        stream->InsertEndChild(flags);
      }
      streamdetails->InsertEndChild(stream);
    }
    fileinfo->InsertEndChild(streamdetails);
    movie->InsertEndChild(fileinfo);
  }  /* if has stream details */

  if (HasContentGeometry())
    KODI::VIDEO::GEOMETRY::SaveContentGeometryXML(*movie, m_contentGeometry.Get());

  // cast
  for (auto it = m_cast.begin(); it != m_cast.end(); ++it)
  {
    // add a <actor> tag
    tinyxml2::XMLElement* cast = document->NewElement("actor");
    tinyxml2::XMLNode* actornode = movie->InsertEndChild(cast);
    XMLUtils::SetString(actornode, "name", it->strName);
    XMLUtils::SetString(actornode, "role", it->strRole);
    XMLUtils::SetInt(actornode, "order", it->order);
    XMLUtils::SetString(actornode, "thumb", it->thumbUrl.GetFirstUrlByType().m_url);
  }
  XMLUtils::SetStringArray(movie, "artist", m_artist);
  XMLUtils::SetStringArray(movie, "showlink", m_showLink);

  SaveTvShowSeasons(movie);

  tinyxml2::XMLElement* resume = document->NewElement("resume");
  XMLUtils::SetDouble(resume, "position", m_resumePoint.timeInSeconds);
  XMLUtils::SetDouble(resume, "total", m_resumePoint.totalTimeInSeconds);
  if (!m_resumePoint.playerState.empty())
  {
    tinyxml2::XMLElement* playerstate = document->NewElement("playerstate");
    CXBMCTinyXML2 doc;
    doc.Parse(m_resumePoint.playerState, "");
    if (doc.RootElement())
      playerstate->InsertEndChild(doc.RootElement()->DeepClone(document));
    resume->InsertEndChild(playerstate);
  }
  movie->InsertEndChild(resume);

  XMLUtils::SetDateTime(movie, "dateadded", m_dateAdded);

  {
    const std::string& lang{GetOriginalLanguage().ToString()};

    if (!lang.empty() && (tag == NFO_ROOT::MOVIE || tag == NFO_ROOT::TV_SHOW))
      XMLUtils::SetString(movie, "originallanguage", lang);
  }

  if (additionalNode)
    movie->InsertEndChild(additionalNode->DeepClone(document));

  return true;
}

bool CVideoInfoTag::SaveTvShowSeasons(tinyxml2::XMLNode* root) const
{
  tinyxml2::XMLDocument* document = root->GetDocument();
  for (const auto& [number, value] : m_seasons)
  {
    if (!value.m_name.empty())
    {
      tinyxml2::XMLElement* season = document->NewElement("namedseason");
      season->SetAttribute("number", number);
      season->InsertEndChild(document->NewText(value.m_name.c_str()));
      if (nullptr == root->InsertEndChild(season))
        return false;
    }

    if (!value.m_plot.empty())
    {
      tinyxml2::XMLElement* season = document->NewElement("seasonplot");
      season->SetAttribute("number", number);
      season->InsertEndChild(document->NewText(value.m_plot.c_str()));
      if (nullptr == root->InsertEndChild(season))
        return false;
    }
  }
  return true;
}

bool CVideoInfoTag::Load(const TiXmlElement *element, bool append, bool prioritise)
{
  if (!element)
    return false;
  if (!append)
    Reset();
  ParseNative(element, prioritise);
  return true;
}

void CVideoInfoTag::Merge(CVideoInfoTag& other)
{
  if (!other.m_director.empty())
    m_director = other.m_director;
  if (!other.m_writingCredits.empty())
    m_writingCredits = other.m_writingCredits;
  if (!other.m_genre.empty())
    m_genre = other.m_genre;
  if (!other.m_country.empty())
    m_country = other.m_country;
  if (!other.m_strTagLine.empty())
    m_strTagLine = other.m_strTagLine;
  if (!other.m_strPlotOutline.empty())
    m_strPlotOutline = other.m_strPlotOutline;
  if (!other.m_strPlot.empty())
    m_strPlot = other.m_strPlot;
  if (other.m_strPictureURL.HasData())
    m_strPictureURL = other.m_strPictureURL;
  if (!other.m_strTitle.empty())
    m_strTitle = other.m_strTitle;
  if (!other.m_strShowTitle.empty())
    m_strShowTitle = other.m_strShowTitle;
  if (!other.m_strOriginalTitle.empty())
    m_strOriginalTitle = other.m_strOriginalTitle;
  if (!other.m_originalLanguage.ToString().empty())
    m_originalLanguage = other.m_originalLanguage;
  if (!other.m_strSortTitle.empty())
    m_strSortTitle = other.m_strSortTitle;
  if (!other.m_cast.empty())
    m_cast = other.m_cast;

  m_set.Merge(other.m_set);

  if (!other.m_tags.empty())
    m_tags = other.m_tags;

  if (!other.m_strFile.empty())
    m_strFile = other.m_strFile;
  if (!other.m_strPath.empty())
    m_strPath = other.m_strPath;

  if (!other.m_strMPAARating.empty())
    m_strMPAARating = other.m_strMPAARating;
  if (!other.m_strFileNameAndPath.empty())
      m_strFileNameAndPath = other.m_strFileNameAndPath;

  if (other.m_premiered.IsValid())
    SetPremiered(other.GetPremiered());

  if (!other.m_strStatus.empty())
    m_strStatus = other.m_strStatus;
  if (!other.m_strProductionCode.empty())
    m_strProductionCode = other.m_strProductionCode;

  if (other.m_firstAired.IsValid())
    m_firstAired = other.m_firstAired;
  if (!other.m_studio.empty())
    m_studio = other.m_studio;
  if (!other.m_strAlbum.empty())
    m_strAlbum = other.m_strAlbum;
  if (!other.m_artist.empty())
    m_artist = other.m_artist;
  if (!other.m_strTrailer.empty())
    m_strTrailer = other.m_strTrailer;
  if (other.m_iTop250)
    m_iTop250 = other.m_iTop250;
  if (other.m_iSeason != -1)
    m_iSeason = other.m_iSeason;
  if (other.m_iEpisode != -1)
    m_iEpisode = other.m_iEpisode;

  if (other.m_iIdUniqueID != -1)
    m_iIdUniqueID = other.m_iIdUniqueID;
  if (!other.m_uniqueIDs.empty())
  {
    m_uniqueIDs = other.m_uniqueIDs;
    m_strDefaultUniqueID = other.m_strDefaultUniqueID;
  }
  if (other.m_iSpecialSortSeason != -1)
    m_iSpecialSortSeason = other.m_iSpecialSortSeason;
  if (other.m_iSpecialSortEpisode != -1)
    m_iSpecialSortEpisode = other.m_iSpecialSortEpisode;

  if (!other.m_ratings.empty())
  {
    m_ratings = other.m_ratings;
    m_strDefaultRating = other.m_strDefaultRating;
  }
  if (other.m_iIdRating != -1)
    m_iIdRating = other.m_iIdRating;
  if (other.m_iUserRating)
    m_iUserRating = other.m_iUserRating;

  if (other.m_iDbId != -1)
    m_iDbId = other.m_iDbId;
  if (other.m_iFileId != -1)
    m_iFileId = other.m_iFileId;
  if (other.m_iBookmarkId != -1)
    m_iBookmarkId = other.m_iBookmarkId;
  if (other.m_iTrack != -1)
    m_iTrack = other.m_iTrack;

  if (other.m_fanart.GetNumFanarts())
    m_fanart = other.m_fanart;

  if (other.m_duration)
    m_duration = other.m_duration;
  if (other.m_lastPlayed.IsValid())
    m_lastPlayed = other.m_lastPlayed;

  if (!other.m_showLink.empty())
    m_showLink = other.m_showLink;
  if (!other.m_seasons.empty())
    m_seasons = other.m_seasons;
  if (other.m_streamDetails.HasItems())
    m_streamDetails = other.m_streamDetails;
  if (other.HasContentGeometry())
    m_contentGeometry = other.m_contentGeometry;
  if (other.IsPlayCountSet())
    SetPlayCount(other.GetPlayCount());

  if (other.HasEpisodeBookmark())
    m_EpBookmark = other.m_EpBookmark;

  if (!other.m_basePath.empty())
    m_basePath = other.m_basePath;
  if (other.m_parentPathID != -1)
    m_parentPathID = other.m_parentPathID;
  if (other.GetResumePoint().IsSet())
    SetResumePoint(other.GetResumePoint());
  if (other.m_iIdShow != -1)
    m_iIdShow = other.m_iIdShow;
  if (other.m_iIdSeason != -1)
    m_iIdSeason = other.m_iIdSeason;

  if (other.m_dateAdded.IsValid())
    m_dateAdded = other.m_dateAdded;

  if (!other.m_type.empty())
    m_type = other.m_type;

  if (other.m_relevance != -1)
    m_relevance = other.m_relevance;
  if (other.m_parsedDetails)
    m_parsedDetails = other.m_parsedDetails;
  if (!other.m_coverArt.empty())
    m_coverArt = other.m_coverArt;
  if (other.m_year != -1)
    m_year = other.m_year;

  m_assetInfo.Merge(other.GetAssetInfo());
  m_hasVideoVersions = other.m_hasVideoVersions;
  m_hasVideoExtras = other.m_hasVideoExtras;
  m_isDefaultVideoVersion = other.m_isDefaultVideoVersion;
}

void CVideoInfoTag::Archive(CArchive& ar)
{
  if (ar.IsStoring())
  {
    ar << m_director;
    ar << m_writingCredits;
    ar << m_genre;
    ar << m_country;
    ar << m_strTagLine;
    ar << m_strPlotOutline;
    ar << m_strPlot;
    ar << m_strPictureURL.GetData();
    ar << m_fanart.m_xml;
    ar << m_strTitle;
    ar << m_strSortTitle;
    ar << m_studio;
    ar << m_strTrailer;
    ar << static_cast<int>(m_cast.size());
    for (const auto& castEntry : m_cast)
    {
      ar << castEntry.strName;
      ar << castEntry.strRole;
      ar << castEntry.order;
      ar << castEntry.thumb;
      ar << castEntry.thumbUrl.GetData();
    }

    m_set.Archive(ar);
    ar << m_tags;
    m_assetInfo.Archive(ar);
    ar << m_hasVideoVersions;
    ar << m_hasVideoExtras;
    ar << m_isDefaultVideoVersion;
    ar << m_duration;
    ar << m_strFile;
    ar << m_strPath;
    ar << m_strMPAARating;
    ar << m_strFileNameAndPath;
    ar << m_strOriginalTitle;
    ar << m_originalLanguage.ToString();
    ar << m_strEpisodeGuide;
    ar << m_premiered;
    ar << m_bHasPremiered;
    ar << m_strStatus;
    ar << m_strProductionCode;
    ar << m_firstAired;
    ar << m_year;
    ar << m_strShowTitle;
    ar << m_strAlbum;
    ar << m_artist;
    ar << (IsPlayCountSet() ? GetPlayCount() : PLAYCOUNT_NOT_SET);
    ar << m_lastPlayed;
    ar << m_iTop250;
    ar << m_iSeason;
    ar << m_iEpisode;
    ar << static_cast<int>(m_uniqueIDs.size());
    for (const auto& [id, value] : m_uniqueIDs)
    {
      ar << id;
      ar << (id == m_strDefaultUniqueID);
      ar << value;
    }
    ar << static_cast<int>(m_ratings.size());
    for (const auto& [name, value] : m_ratings)
    {
      ar << name;
      ar << (name == m_strDefaultRating);
      ar << value.rating;
      ar << value.votes;
    }
    ar << m_iUserRating;
    ar << m_iDbId;
    ar << m_iFileId;
    ar << m_iSpecialSortSeason;
    ar << m_iSpecialSortEpisode;
    ar << m_iBookmarkId;
    ar << m_iTrack;
    ar << dynamic_cast<IArchivable&>(m_streamDetails);
    KODI::VIDEO::GEOMETRY::Archive(ar, m_contentGeometry);
    ar << m_showLink;
    ar << static_cast<int>(m_seasons.size());
    for (const auto& [number, attr] : m_seasons)
    {
      ar << number;
      ar << attr.m_name;
      ar << attr.m_plot;
    }
    ar << m_EpBookmark.playerState;
    ar << m_EpBookmark.timeInSeconds;
    ar << m_basePath;
    ar << m_parentPathID;
    ar << m_resumePoint.timeInSeconds;
    ar << m_resumePoint.totalTimeInSeconds;
    ar << m_resumePoint.playerState;
    ar << m_iIdShow;
    ar << m_dateAdded.GetAsDBDateTime();
    ar << m_type;
    ar << m_relevance;
    ar << m_iIdSeason;
    ar << m_coverArt.size();
    for (auto& it : m_coverArt)
      ar << it;
  }
  else
  {
    ar >> m_director;
    ar >> m_writingCredits;
    ar >> m_genre;
    ar >> m_country;
    ar >> m_strTagLine;
    ar >> m_strPlotOutline;
    ar >> m_strPlot;
    std::string data;
    ar >> data;
    m_strPictureURL.SetData(data);
    ar >> m_fanart.m_xml;
    ar >> m_strTitle;
    ar >> m_strSortTitle;
    ar >> m_studio;
    ar >> m_strTrailer;
    int iCastSize;
    ar >> iCastSize;
    m_cast.reserve(iCastSize);
    for (int i = 0; i < iCastSize; ++i)
    {
      SActorInfo& info = m_cast.emplace_back();
      ar >> info.strName;
      ar >> info.strRole;
      ar >> info.order;
      ar >> info.thumb;
      std::string strXml;
      ar >> strXml;
      info.thumbUrl.ParseFromData(std::move(strXml));
    }

    m_set.Archive(ar);
    ar >> m_tags;
    m_assetInfo.Archive(ar);
    ar >> m_hasVideoVersions;
    ar >> m_hasVideoExtras;
    ar >> m_isDefaultVideoVersion;
    ar >> m_duration;
    ar >> m_strFile;
    ar >> m_strPath;
    ar >> m_strMPAARating;
    ar >> m_strFileNameAndPath;
    ar >> m_strOriginalTitle;
    std::string originalLanguage;
    ar >> originalLanguage;
    m_originalLanguage = KODI::LANGUAGE::CLanguageTag::Parse(originalLanguage);
    ar >> m_strEpisodeGuide;
    ar >> m_premiered;
    ar >> m_bHasPremiered;
    ar >> m_strStatus;
    ar >> m_strProductionCode;
    ar >> m_firstAired;
    ar >> m_year;
    ar >> m_strShowTitle;
    ar >> m_strAlbum;
    ar >> m_artist;
    ar >> m_playCount;
    ar >> m_lastPlayed;
    ar >> m_iTop250;
    ar >> m_iSeason;
    ar >> m_iEpisode;
    int iUniqueIDSize;
    ar >> iUniqueIDSize;
    for (int i = 0; i < iUniqueIDSize; ++i)
    {
      std::string value;
      std::string name;
      bool defaultUniqueID;
      ar >> name;
      ar >> defaultUniqueID;
      ar >> value;
      SetUniqueID(value, name);
      if (defaultUniqueID)
        m_strDefaultUniqueID = name;
    }
    int iRatingSize;
    ar >> iRatingSize;
    for (int i = 0; i < iRatingSize; ++i)
    {
      CRating rating;
      std::string name;
      bool defaultRating;
      ar >> name;
      ar >> defaultRating;
      ar >> rating.rating;
      ar >> rating.votes;
      SetRating(rating, name);
      if (defaultRating)
        m_strDefaultRating = name;
    }
    ar >> m_iUserRating;
    ar >> m_iDbId;
    ar >> m_iFileId;
    ar >> m_iSpecialSortSeason;
    ar >> m_iSpecialSortEpisode;
    ar >> m_iBookmarkId;
    ar >> m_iTrack;
    ar >> dynamic_cast<IArchivable&>(m_streamDetails);
    KODI::VIDEO::GEOMETRY::Archive(ar, m_contentGeometry);
    ar >> m_showLink;
    int namedSeasonSize;
    ar >> namedSeasonSize;
    for (int i = 0; i < namedSeasonSize; ++i)
    {
      int seasonNumber;
      ar >> seasonNumber;
      CVideoInfoTag::SeasonAttributes attr;
      ar >> attr.m_name;
      ar >> attr.m_plot;
      m_seasons.try_emplace(seasonNumber, attr);
    }
    ar >> m_EpBookmark.playerState;
    ar >> m_EpBookmark.timeInSeconds;
    ar >> m_basePath;
    ar >> m_parentPathID;
    ar >> m_resumePoint.timeInSeconds;
    ar >> m_resumePoint.totalTimeInSeconds;
    ar >> m_resumePoint.playerState;
    ar >> m_iIdShow;

    std::string dateAdded;
    ar >> dateAdded;
    m_dateAdded.SetFromDBDateTime(dateAdded);
    ar >> m_type;
    ar >> m_relevance;
    ar >> m_iIdSeason;
    size_t size;
    ar >> size;
    m_coverArt.resize(size);
    for (size_t i = 0; i < size; ++i)
      ar >> m_coverArt[i];
  }
}

void CVideoInfoTag::Serialize(CVariant& value) const
{
  value["director"] = m_director;
  value["writer"] = m_writingCredits;
  value["genre"] = m_genre;
  value["country"] = m_country;
  value["tagline"] = m_strTagLine;
  value["plotoutline"] = m_strPlotOutline;
  value["plot"] = m_strPlot;
  value["title"] = m_strTitle;
  value["votes"] = std::to_string(GetRating().votes);
  value["studio"] = m_studio;
  value["trailer"] = m_strTrailer;
  value["cast"] = CVariant(CVariant::VariantTypeArray);
  for (const auto& person : m_cast)
  {
    CVariant actor;
    actor["name"] = person.strName;
    actor["role"] = person.strRole;
    actor["order"] = person.order;
    if (!person.thumb.empty())
      actor["thumbnail"] = IMAGE_FILES::URLFromFile(person.thumb);
    value["cast"].push_back(std::move(actor));
  }
  m_set.Serialize(value);
  value["tag"] = m_tags;
  m_assetInfo.Serialize(value);
  value["hasvideoversions"] = m_hasVideoVersions;
  value["hasvideoextras"] = m_hasVideoExtras;
  value["isdefaultvideoversion"] = m_isDefaultVideoVersion;
  value["runtime"] = GetDuration();
  value["file"] = m_strFile;
  value["path"] = m_strPath;
  value["imdbnumber"] = GetUniqueID();
  value["mpaa"] = m_strMPAARating;
  value["filenameandpath"] = m_strFileNameAndPath;
  value["originaltitle"] = m_strOriginalTitle;
  value["originallanguage"] = m_originalLanguage.ToString();
  value["sorttitle"] = m_strSortTitle;
  value["episodeguide"] = m_strEpisodeGuide;
  value["premiered"] = m_premiered.IsValid() ? m_premiered.GetAsDBDate() : StringUtils::Empty;
  value["status"] = m_strStatus;
  value["productioncode"] = m_strProductionCode;
  value["firstaired"] = m_firstAired.IsValid() ? m_firstAired.GetAsDBDate() : StringUtils::Empty;
  value["showtitle"] = m_strShowTitle;
  value["album"] = m_strAlbum;
  value["artist"] = m_artist;
  value["playcount"] = GetPlayCount();
  value["lastplayed"] = m_lastPlayed.IsValid() ? m_lastPlayed.GetAsDBDateTime() : StringUtils::Empty;
  value["top250"] = m_iTop250;
  value["year"] = GetYear();
  value["season"] = m_iSeason;
  value["episode"] = m_iEpisode;
  for (const auto& i : m_uniqueIDs)
    value["uniqueid"][i.first] = i.second;

  value["rating"] = GetRating().rating;
  CVariant ratings{CVariant::VariantTypeObject};
  for (const auto& [ratingname, ratingvalue] : m_ratings)
  {
    CVariant rating;
    rating["rating"] = ratingvalue.rating;
    rating["votes"] = ratingvalue.votes;
    rating["default"] = (ratingname == m_strDefaultRating);

    ratings[ratingname] = rating;
  }
  value["ratings"] = ratings;
  value["userrating"] = m_iUserRating;
  value["dbid"] = m_iDbId;
  value["fileid"] = m_iFileId;
  value["track"] = m_iTrack;
  value["showlink"] = m_showLink;
  m_streamDetails.Serialize(value["streamdetails"]);
  CVariant resume{CVariant::VariantTypeObject};
  resume["position"] = m_resumePoint.timeInSeconds;
  resume["total"] = m_resumePoint.totalTimeInSeconds;
  value["resume"] = resume;
  value["tvshowid"] = m_iIdShow;
  value["dateadded"] = m_dateAdded.IsValid() ? m_dateAdded.GetAsDBDateTime() : StringUtils::Empty;
  value["type"] = m_type;
  value["seasonid"] = m_iIdSeason;
  value["specialsortseason"] = m_iSpecialSortSeason;
  value["specialsortepisode"] = m_iSpecialSortEpisode;
}

int CVideoInfoTag::GetDescribedAudioStreamIndex() const
{
  switch (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOLIBRARY_LANGUAGEDETAILS))
  {
    case CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_DEFAULT:
      return m_streamDetails.GetDefaultAudioStreamIndex();

    case CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_BEST:
      return 0; // idx 0 is the technically best stream

    case CSettings::VIDEOLIBRARY_LANGUAGE_DETAILS_PLAYER:
    default:
      return m_streamDetails.GetPreferredAudioStreamIndex(StreamUtils::AudioPreferences::Current());
  }
}

void CVideoInfoTag::ToSortable(SortItem& sortable, Field field) const
{
  switch (field)
  {
    case Field::DIRECTOR:
      sortable[Field::DIRECTOR] = m_director;
      break;
    case Field::WRITER:
      sortable[Field::WRITER] = m_writingCredits;
      break;
    case Field::GENRE:
      sortable[Field::GENRE] = m_genre;
      break;
    case Field::COUNTRY:
      sortable[Field::COUNTRY] = m_country;
      break;
    case Field::TAGLINE:
      sortable[Field::TAGLINE] = m_strTagLine;
      break;
    case Field::PLOT_OUTLINE:
      sortable[Field::PLOT_OUTLINE] = m_strPlotOutline;
      break;
    case Field::PLOT:
      sortable[Field::PLOT] = m_strPlot;
      break;
    case Field::TITLE:
    {
      // make sure not to overwrite an existing title with an empty one
      std::string title = m_strTitle;
      if (!title.empty() || !sortable.contains(Field::TITLE))
        sortable[Field::TITLE] = title;
      break;
    }
    case Field::VOTES:
      sortable[Field::VOTES] = GetRating().votes;
      break;
    case Field::STUDIO:
      sortable[Field::STUDIO] = m_studio;
      break;
    case Field::TRAILER:
      sortable[Field::TRAILER] = m_strTrailer;
      break;
    case Field::SET:
      sortable[Field::SET] = m_set.GetTitle();
      break;
    case Field::TIME:
      sortable[Field::TIME] = GetDuration();
      break;
    case Field::FILENAME:
      sortable[Field::FILENAME] = m_strFile;
      break;
    case Field::MPAA:
      sortable[Field::MPAA] = m_strMPAARating;
      break;
    case Field::PATH:
    {
      // make sure not to overwrite an existing path with an empty one
      std::string path = GetPath();
      if (!path.empty() || !sortable.contains(Field::PATH))
        sortable[Field::PATH] = path;
      break;
    }
    case Field::SORT_TITLE:
    {
      sortable[Field::SORT_TITLE] = m_strSortTitle;
      break;
    }
    case Field::ORIGINAL_TITLE:
    {
      sortable[Field::ORIGINAL_TITLE] = m_strOriginalTitle;
      break;
    }
    case Field::TVSHOW_STATUS:
      sortable[Field::TVSHOW_STATUS] = m_strStatus;
      break;
    case Field::PRODUCTION_CODE:
      sortable[Field::PRODUCTION_CODE] = m_strProductionCode;
      break;
    case Field::AIR_DATE:
    {
      if (m_firstAired.IsValid())
        sortable[Field::AIR_DATE] = m_firstAired.GetAsDBDate();
      else if (m_premiered.IsValid())
        sortable[Field::AIR_DATE] = m_premiered.GetAsDBDate();
      else
        sortable[Field::AIR_DATE] = StringUtils::Empty;
      break;
    }
    case Field::TVSHOW_TITLE:
      sortable[Field::TVSHOW_TITLE] = m_strShowTitle;
      break;
    case Field::ALBUM:
      sortable[Field::ALBUM] = m_strAlbum;
      break;
    case Field::ARTIST:
      sortable[Field::ARTIST] = m_artist;
      break;
    case Field::PLAYCOUNT:
      sortable[Field::PLAYCOUNT] = GetPlayCount();
      break;
    case Field::LAST_PLAYED:
      sortable[Field::LAST_PLAYED] =
          m_lastPlayed.IsValid() ? m_lastPlayed.GetAsDBDateTime() : StringUtils::Empty;
      break;
    case Field::TOP250:
      sortable[Field::TOP250] = m_iTop250;
      break;
    case Field::YEAR:
      sortable[Field::YEAR] = GetYear();
      break;
    case Field::SEASON:
      sortable[Field::SEASON] = m_iSeason;
      break;
    case Field::EPISODE_NUMBER:
      sortable[Field::EPISODE_NUMBER] = m_iEpisode;
      break;
    case Field::NUMBER_OF_EPISODES:
      sortable[Field::NUMBER_OF_EPISODES] = m_iEpisode;
      break;
    case Field::NUMBER_OF_WATCHED_EPISODES:
      sortable[Field::NUMBER_OF_WATCHED_EPISODES] = m_iEpisode;
      break;
    case Field::EPISODE_NUMBER_SPECIAL_SORT:
      sortable[Field::EPISODE_NUMBER_SPECIAL_SORT] = m_iSpecialSortEpisode;
      break;
    case Field::SEASON_SPECIAL_SORT:
      sortable[Field::SEASON_SPECIAL_SORT] = m_iSpecialSortSeason;
      break;
    case Field::RATING:
      sortable[Field::RATING] = GetRating().rating;
      break;
    case Field::USER_RATING:
      sortable[Field::USER_RATING] = m_iUserRating;
      break;
    case Field::ID:
      sortable[Field::ID] = m_iDbId;
      break;
    case Field::TRACK_NUMBER:
      sortable[Field::TRACK_NUMBER] = m_iTrack;
      break;
    case Field::TAG:
      sortable[Field::TAG] = m_tags;
      break;
    case Field::VIDEO_ASSET_TITLE:
      sortable[Field::VIDEO_ASSET_TITLE] = m_assetInfo.GetTitle();
      break;

    case Field::VIDEO_RESOLUTION:
      sortable[Field::VIDEO_RESOLUTION] = m_streamDetails.GetVideoHeight();
      break;
    case Field::VIDEO_ASPECT_RATIO:
      sortable[Field::VIDEO_ASPECT_RATIO] = m_streamDetails.GetVideoAspect();
      break;
    case Field::VIDEO_CODEC:
      sortable[Field::VIDEO_CODEC] = m_streamDetails.GetVideoCodec();
      break;
    case Field::STEREO_MODE:
      sortable[Field::STEREO_MODE] = m_streamDetails.GetStereoMode();
      break;

    case Field::AUDIO_CHANNELS:
    case Field::AUDIO_CODEC:
    case Field::AUDIO_LANGUAGE:
    {
      // Order by the stream the GUI describes, rather than by a stream the list does not show
      const int idx{GetDescribedAudioStreamIndex()};
      if (field == Field::AUDIO_CHANNELS)
        sortable[Field::AUDIO_CHANNELS] = m_streamDetails.GetAudioChannels(idx);
      else if (field == Field::AUDIO_CODEC)
        sortable[Field::AUDIO_CODEC] = m_streamDetails.GetAudioCodec(idx);
      else
        sortable[Field::AUDIO_LANGUAGE] = m_streamDetails.GetAudioLanguage(idx).ToString();
      break;
    }

    case Field::SUBTITLE_LANGUAGE:
      sortable[Field::SUBTITLE_LANGUAGE] = m_streamDetails.GetSubtitleLanguage().ToString();
      break;

    case Field::IN_PROGRESS:
      sortable[Field::IN_PROGRESS] = m_resumePoint.IsPartWay();
      break;
    case Field::DATE_ADDED:
      sortable[Field::DATE_ADDED] =
          m_dateAdded.IsValid() ? m_dateAdded.GetAsDBDateTime() : StringUtils::Empty;
      break;
    case Field::MEDIA_TYPE:
      sortable[Field::MEDIA_TYPE] = m_type;
      break;
    case Field::RELEVANCE:
      sortable[Field::RELEVANCE] = m_relevance;
      break;
    default:
      break;
  }
}

int CVideoInfoTag::GetDatabaseId() const
{
  return m_iDbId;
}

CRating CVideoInfoTag::GetRating(std::string type) const
{
  if (type.empty())
    type = m_strDefaultRating;

  const auto& rating = m_ratings.find(type);
  if (rating == m_ratings.end())
    return CRating();

  return rating->second;
}

const std::string& CVideoInfoTag::GetDefaultRating() const
{
  return m_strDefaultRating;
}

bool CVideoInfoTag::HasYear() const
{
  return m_year > 0 || m_firstAired.IsValid() || m_premiered.IsValid();
}

int CVideoInfoTag::GetYear() const
{
  if (m_year > 0)
    return m_year;
  if (m_firstAired.IsValid())
    return GetFirstAired().GetYear();
  if (m_premiered.IsValid())
    return GetPremiered().GetYear();
  return 0;
}

bool CVideoInfoTag::HasPremiered() const
{
  return m_bHasPremiered;
}

const CDateTime& CVideoInfoTag::GetPremiered() const
{
  return m_premiered;
}

const CDateTime& CVideoInfoTag::GetFirstAired() const
{
  return m_firstAired;
}

std::string CVideoInfoTag::GetUniqueID(std::string type) const
{
  if (type.empty())
    type = m_strDefaultUniqueID;

  const auto& uniqueid = m_uniqueIDs.find(type);
  if (uniqueid == m_uniqueIDs.end())
    return "";

  return uniqueid->second;
}

const std::map<std::string, std::string, std::less<>>& CVideoInfoTag::GetUniqueIDs() const
{
  return m_uniqueIDs;
}

const std::string& CVideoInfoTag::GetDefaultUniqueID() const
{
  return m_strDefaultUniqueID;
}

bool CVideoInfoTag::HasEpisodeBookmark() const
{
  return std::isfinite(m_EpBookmark.timeInSeconds) && m_EpBookmark.timeInSeconds >= 0.0;
}

bool CVideoInfoTag::HasUniqueID() const
{
  return !m_uniqueIDs.empty();
}

bool CVideoInfoTag::HasConflictingUniqueID(const CVideoInfoTag& other) const
{
  // Old records may have the type 'unknown', which does not identify the kind of id
  return std::ranges::any_of(m_uniqueIDs,
                             [&other](const auto& id)
                             {
                               const auto it{other.m_uniqueIDs.find(id.first)};
                               return id.first != KODI::VIDEO::UNIQUE_ID::UNKNOWN &&
                                      !id.second.empty() && it != other.m_uniqueIDs.end() &&
                                      !it->second.empty() && it->second != id.second;
                             });
}

std::string CVideoInfoTag::GetCast(const std::string& separator,
                                   bool bIncludeRole /*= false*/) const
{
  const std::string sep{separator.empty() ? "\n" : separator};
  std::string strLabel;
  for (auto it = m_cast.begin(); it != m_cast.end(); ++it)
  {
    std::string character;
    if (it->strRole.empty() || !bIncludeRole)
      character = StringUtils::Format("{}{}", it->strName, sep);
    else
      character = StringUtils::Format(
          "{} {} {}{}", it->strName,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20347), it->strRole,
          sep);
    strLabel += character;
  }
  return StringUtils::TrimRight(strLabel, sep);
}

void CVideoInfoTag::ParseNative(const TiXmlElement* movie, bool prioritise)
{
  std::string value;
  float fValue;

  if (StringUtils::ToLower(XMLUtils::GetAttribute(movie, "override")) == "true")
    SetOverride(true);

  if (XMLUtils::GetString(movie, "title", value))
    SetTitle(value);

  if (XMLUtils::GetString(movie, "originaltitle", value))
    SetOriginalTitle(value);

  if (XMLUtils::GetString(movie, "showtitle", value))
    SetShowTitle(value);

  if (XMLUtils::GetString(movie, "sorttitle", value))
    SetSortTitle(value);

  const TiXmlElement* node = movie->FirstChildElement("ratings");
  if (node)
  {
    for (const TiXmlElement* child = node->FirstChildElement("rating"); child != nullptr; child = child->NextSiblingElement("rating"))
    {
      CRating r;
      std::string name;
      if (child->QueryStringAttribute("name", &name) != TIXML_SUCCESS)
        name = "default";
      XMLUtils::GetFloat(child, "value", r.rating);
      if (XMLUtils::GetString(child, "votes", value))
        r.votes = StringUtils::ReturnDigits(value);
      int max_value = 10;
      if ((child->QueryIntAttribute("max", &max_value) == TIXML_SUCCESS) && max_value >= 1)
        r.rating = r.rating / static_cast<float>(max_value) *
                   10.0f; // Normalise the Movie Rating to between 1 and 10
      SetRating(r, name);
      bool isDefault = false;
      // guard against assert in tinyxml
      const char* rAtt = child->Attribute("default", static_cast<int*>(nullptr));
      if (rAtt && strlen(rAtt) != 0 &&
          (child->QueryBoolAttribute("default", &isDefault) == TIXML_SUCCESS) && isDefault)
        m_strDefaultRating = name;
    }
  }
  else if (XMLUtils::GetFloat(movie, "rating", fValue))
  {
    CRating r(fValue, 0);
    if (XMLUtils::GetString(movie, "votes", value))
      r.votes = StringUtils::ReturnDigits(value);
    int max_value = 10;
    const TiXmlElement* rElement = movie->FirstChildElement("rating");
    if (rElement && (rElement->QueryIntAttribute("max", &max_value) == TIXML_SUCCESS) && max_value >= 1)
      r.rating = r.rating / static_cast<float>(max_value) *
                 10.0f; // Normalise the Movie Rating to between 1 and 10
    SetRating(r, "default");
    m_strDefaultRating = "default";
  }
  XMLUtils::GetInt(movie, "userrating", m_iUserRating);

  const TiXmlElement* epbookmark = movie->FirstChildElement("episodebookmark");
  if (epbookmark)
  {
    if (ReadEpisodeBookmarkPosition(epbookmark->FirstChildElement("position"),
                                    m_EpBookmark.timeInSeconds))
    {
      XMLUtils::GetDouble(epbookmark, "total", m_EpBookmark.totalTimeInSeconds);
      const TiXmlElement* playerstate = epbookmark->FirstChildElement("playerstate");
      if (playerstate)
      {
        const TiXmlElement* value = playerstate->FirstChildElement();
        if (value)
          m_EpBookmark.playerState << *value;
      }
    }
  }
  else
  {
    // Kodi 16 and earlier exported <epbookmark>0.000000</epbookmark> for every video
    double position;
    if (ReadEpisodeBookmarkPosition(movie->FirstChildElement("epbookmark"), position) &&
        position > 0.0)
      m_EpBookmark.timeInSeconds = position;
  }

  int max_value = 10;
  const TiXmlElement* urElement = movie->FirstChildElement("userrating");
  if (urElement && (urElement->QueryIntAttribute("max", &max_value) == TIXML_SUCCESS) && max_value >= 1)
    m_iUserRating = m_iUserRating / max_value * 10; // Normalise the user Movie Rating to between 1 and 10
  XMLUtils::GetInt(movie, "top250", m_iTop250);
  XMLUtils::GetInt(movie, "season", m_iSeason);
  XMLUtils::GetInt(movie, "episode", m_iEpisode);
  XMLUtils::GetInt(movie, "track", m_iTrack);

  XMLUtils::GetInt(movie, "displayseason", m_iSpecialSortSeason);
  XMLUtils::GetInt(movie, "displayepisode", m_iSpecialSortEpisode);
  int after=0;
  XMLUtils::GetInt(movie, "displayafterseason",after);
  if (after > 0)
  {
    m_iSpecialSortSeason = after;
    m_iSpecialSortEpisode = 0x1000; // should be more than any realistic episode number
  }

  if (XMLUtils::GetString(movie, "outline", value))
    SetPlotOutline(value);

  if (XMLUtils::GetString(movie, "plot", value))
    SetPlot(value);

  if (XMLUtils::GetString(movie, "tagline", value))
    SetTagLine(value);


  if (XMLUtils::GetString(movie, "runtime", value) && !value.empty())
    m_duration = GetDurationFromMinuteString(StringUtils::Trim(value));

  if (XMLUtils::GetString(movie, "mpaa", value))
    SetMPAARating(value);

  XMLUtils::GetInt(movie, "playcount", m_playCount);
  XMLUtils::GetDate(movie, "lastplayed", m_lastPlayed);

  if (XMLUtils::GetString(movie, "file", value))
    SetFile(value);

  if (XMLUtils::GetString(movie, "path", value))
    SetPath(value);

  const TiXmlElement* uniqueid = movie->FirstChildElement("uniqueid");
  if (uniqueid == nullptr)
  {
    if (XMLUtils::GetString(movie, "id", value))
      SetUniqueID(value);
  }
  else
  {
    for (; uniqueid != nullptr; uniqueid = uniqueid->NextSiblingElement("uniqueid"))
    {
      if (uniqueid->FirstChild())
      {
        if (uniqueid->QueryStringAttribute("type", &value) == TIXML_SUCCESS)
          SetUniqueID(uniqueid->FirstChild()->ValueStr(), value);
        else
          SetUniqueID(uniqueid->FirstChild()->ValueStr());
        bool isDefault;
        if (m_strDefaultUniqueID == KODI::VIDEO::UNIQUE_ID::UNKNOWN &&
            (uniqueid->QueryBoolAttribute("default", &isDefault) == TIXML_SUCCESS) && isDefault)
        {
          m_strDefaultUniqueID = value;
        }
      }
    }
  }

  if (XMLUtils::GetString(movie, "filenameandpath", value))
    SetFileNameAndPath(value);
  // Note <playlist> is not parsed here - it is a bluray playlist, not part of the tag.
  // See CNfoFile::GetBlurayPlaylist()

  XMLUtils::GetBoolean(movie, "hasvideoversions", m_hasVideoVersions);
  XMLUtils::GetBoolean(movie, "isdefaultvideoversion", m_isDefaultVideoVersion);

  if (XMLUtils::GetDate(movie, "premiered", m_premiered))
  {
    m_bHasPremiered = true;
  }
  else
  {
    int year;
    if (XMLUtils::GetInt(movie, "year", year))
      SetYear(year);
  }

  if (XMLUtils::GetString(movie, "status", value))
    SetStatus(value);

  if (XMLUtils::GetString(movie, "code", value))
    SetProductionCode(value);

  XMLUtils::GetDate(movie, "aired", m_firstAired);

  if (XMLUtils::GetString(movie, "album", value))
    SetAlbum(value);

  if (XMLUtils::GetString(movie, "trailer", value))
    SetTrailer(value);

  if (XMLUtils::GetString(movie, "basepath", value))
    SetBasePath(value);

  // make sure the picture URLs have been parsed
  m_strPictureURL.Parse();
  size_t iThumbCount = m_strPictureURL.GetUrls().size();
  std::string xmlAdd = m_strPictureURL.GetData();

  const TiXmlElement* thumb = movie->FirstChildElement("thumb");
  while (thumb)
  {
    m_strPictureURL.ParseAndAppendUrl(thumb);
    if (prioritise)
    {
      std::string temp;
      temp << *thumb;
      xmlAdd = temp+xmlAdd;
    }
    thumb = thumb->NextSiblingElement("thumb");
  }

  // prioritise thumbs from nfos
  if (prioritise && iThumbCount && iThumbCount != m_strPictureURL.GetUrls().size())
  {
    auto thumbUrls = m_strPictureURL.GetUrls();
    std::ranges::rotate(thumbUrls, thumbUrls.begin() + iThumbCount);
    m_strPictureURL.SetUrls(thumbUrls);
    m_strPictureURL.SetData(xmlAdd);
  }

  const std::string itemSeparator = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator;

  std::vector<std::string> genres(m_genre);
  if (XMLUtils::GetStringArray(movie, "genre", genres, prioritise, itemSeparator))
    SetGenre(genres);

  std::vector<std::string> country(m_country);
  if (XMLUtils::GetStringArray(movie, "country", country, prioritise, itemSeparator))
    SetCountry(country);

  std::vector<std::string> credits(m_writingCredits);
  if (XMLUtils::GetStringArray(movie, "credits", credits, prioritise, itemSeparator))
    SetWritingCredits(credits);

  std::vector<std::string> director(m_director);
  if (XMLUtils::GetStringArray(movie, "director", director, prioritise, itemSeparator))
    SetDirector(director);

  std::vector<std::string> showLink(m_showLink);
  if (XMLUtils::GetStringArray(movie, "showlink", showLink, prioritise, itemSeparator))
    SetShowLink(showLink);

  if (nullptr != movie->FirstChildElement("namedseason") ||
      nullptr != movie->FirstChildElement("seasonplot"))
    m_seasons.clear();

  const TiXmlElement* namedSeason = movie->FirstChildElement("namedseason");
  while (namedSeason != nullptr)
  {
    if (namedSeason->FirstChild() != nullptr)
    {
      int seasonNumber;
      std::string seasonName = namedSeason->FirstChild()->ValueStr();
      if (!seasonName.empty() && namedSeason->Attribute("number", &seasonNumber) != nullptr)
        m_seasons.try_emplace(seasonNumber,
                              CVideoInfoTag::SeasonAttributes{.m_name = seasonName, .m_plot = ""});
    }

    namedSeason = namedSeason->NextSiblingElement("namedseason");
  }

  const TiXmlElement* seasonPlot = movie->FirstChildElement("seasonplot");
  while (seasonPlot != nullptr)
  {
    if (seasonPlot->FirstChild() != nullptr)
    {
      int seasonNumber;
      std::string plot = seasonPlot->FirstChild()->ValueStr();
      if (!plot.empty() && seasonPlot->Attribute("number", &seasonNumber) != nullptr)
      {
        // executed after reading the season names so an entry for the season number may already
        // exist and the data has to be combined.
        auto [it, inserted] = m_seasons.try_emplace(
            seasonNumber, CVideoInfoTag::SeasonAttributes{.m_name = "", .m_plot = plot});
        if (!inserted)
          it->second.m_plot = plot;
      }
    }

    seasonPlot = seasonPlot->NextSiblingElement("seasonplot");
  }

  // cast
  node = movie->FirstChildElement("actor");
  if (node && node->FirstChild() && prioritise)
    m_cast.clear();
  while (node)
  {
    const TiXmlNode *actor = node->FirstChild("name");
    if (actor && actor->FirstChild())
    {
      const char* clear = node->Attribute("clear");
      if (clear && StringUtils::CompareNoCase(clear, "true") == 0)
        m_cast.clear();

      SActorInfo& info = m_cast.emplace_back();

      info.strName = actor->FirstChild()->Value();

      if (XMLUtils::GetString(node, "role", value))
        info.strRole = StringUtils::Trim(value);

      XMLUtils::GetInt(node, "order", info.order);
      const TiXmlElement* thumbnode = node->FirstChildElement("thumb");
      while (thumbnode)
      {
        info.thumbUrl.ParseAndAppendUrl(thumbnode);
        thumbnode = thumbnode->NextSiblingElement("thumb");
      }
    }
    node = node->NextSiblingElement("actor");
  }

  // Pre-Jarvis NFO file:
  // <set>A set</set>
  if (XMLUtils::GetString(movie, "set", value))
    SetSet(value);
  // Jarvis+:
  // <set><name>A set</name><overview>A set with a number of movies...</overview></set>
  node = movie->FirstChildElement("set");
  if (node)
  {
    // No name, no set
    if (XMLUtils::GetString(node, "name", value))
    {
      SetSet(value);
      if (XMLUtils::GetString(node, "overview", value))
        SetSetOverview(value);
    }
  }

  std::vector<std::string> tags(m_tags);
  if (XMLUtils::GetStringArray(movie, "tag", tags, prioritise, itemSeparator))
    SetTags(tags);

  m_assetInfo.ParseNative(movie);

  std::vector<std::string> studio(m_studio);
  if (XMLUtils::GetStringArray(movie, "studio", studio, prioritise, itemSeparator))
    SetStudio(studio);

  // artists
  std::vector<std::string> artist(m_artist);
  node = movie->FirstChildElement("artist");
  if (node && node->FirstChild() && prioritise)
    artist.clear();
  while (node)
  {
    const TiXmlNode* pNode = node->FirstChild("name");
    const char* pValue{nullptr};
    if (pNode && pNode->FirstChild())
      pValue = pNode->FirstChild()->Value();
    else if (node->FirstChild())
      pValue = node->FirstChild()->Value();
    if (pValue)
    {
      const char* clear = node->Attribute("clear");
      if (clear && StringUtils::CompareNoCase(clear, "true") == 0)
        artist.clear();
      std::vector<std::string> newArtists = StringUtils::Split(pValue, itemSeparator);
      artist.insert(artist.end(), newArtists.begin(), newArtists.end());
    }
    node = node->NextSiblingElement("artist");
  }
  SetArtist(artist);

  if (const auto record = KODI::VIDEO::GEOMETRY::LoadContentGeometryXML(*movie))
    m_contentGeometry.Set(*record);

  node = movie->FirstChildElement("fileinfo");
  if (node)
  {
    // Try to pull from fileinfo/streamdetails/[video|audio|subtitle]
    const TiXmlNode *nodeStreamDetails = node->FirstChild("streamdetails");
    if (nodeStreamDetails)
    {
      const TiXmlNode* nodeDetail{nullptr};
      while ((nodeDetail = nodeStreamDetails->IterateChildren("audio", nodeDetail)))
      {
        auto* p = new CStreamDetailAudio();
        if (XMLUtils::GetString(nodeDetail, "codec", value))
          p->m_strCodec = StringUtils::Trim(value);

        if (XMLUtils::GetString(nodeDetail, "language", value))
          p->m_language = LanguageFromNfo(value, "audio");

        XMLUtils::GetInt(nodeDetail, "channels", p->m_iChannels);

        p->m_flags = ParseStreamFlags(nodeDetail);

        StringUtils::ToLower(p->m_strCodec);
        p->m_strCodec = StreamUtils::NormalizeAudioCodecName(p->m_strCodec);
        m_streamDetails.AddStream(p);
      }
      nodeDetail = nullptr;
      while ((nodeDetail = nodeStreamDetails->IterateChildren("video", nodeDetail)))
      {
        auto* p = new CStreamDetailVideo();
        if (XMLUtils::GetString(nodeDetail, "codec", value))
          p->m_strCodec = StringUtils::Trim(value);

        XMLUtils::GetFloat(nodeDetail, "aspect", p->m_fAspect);
        XMLUtils::GetInt(nodeDetail, "width", p->m_iWidth);
        XMLUtils::GetInt(nodeDetail, "height", p->m_iHeight);
        XMLUtils::GetInt(nodeDetail, "durationinseconds", p->m_iDuration);
        if (XMLUtils::GetString(nodeDetail, "stereomode", value))
          p->m_strStereoMode = StringUtils::Trim(value);
        if (XMLUtils::GetString(nodeDetail, "language", value))
          p->m_language = LanguageFromNfo(value, "video");
        if (XMLUtils::GetString(nodeDetail, "hdrtype", value))
          p->m_strHdrType = StringUtils::Trim(value);
        if (XMLUtils::GetString(nodeDetail, "hdrdetail", value))
          p->m_strHdrDetail = StringUtils::Trim(value);

        StringUtils::ToLower(p->m_strCodec);
        StringUtils::ToLower(p->m_strStereoMode);
        StringUtils::ToLower(p->m_strHdrType);
        m_streamDetails.AddStream(p);
      }
      nodeDetail = nullptr;
      while ((nodeDetail = nodeStreamDetails->IterateChildren("subtitle", nodeDetail)))
      {
        auto* p = new CStreamDetailSubtitle();
        if (XMLUtils::GetString(nodeDetail, "language", value))
          p->m_language = LanguageFromNfo(value, "subtitle");

        p->m_flags = ParseStreamFlags(nodeDetail);
        m_streamDetails.AddStream(p);
      }
    }
    m_streamDetails.SetSources(CStreamDetail::NFO);
    m_streamDetails.DetermineBestStreams();
  }  /* if fileinfo */

  if (m_strEpisodeGuide.empty())
  {
    const TiXmlElement* epguide = movie->FirstChildElement("episodeguide");
    if (epguide)
    {
      // DEPRECIATE ME - support for old XML-encoded <episodeguide> blocks.
      if (epguide->FirstChild() &&
          StringUtils::CompareNoCase("<episodeguide", epguide->FirstChild()->Value(), 13) == 0)
      {
        m_strEpisodeGuide = epguide->FirstChild()->Value();
      }
      // Store plain text (e.g. json) unescaped, as a scraper would
      else if (!epguide->FirstChildElement() && epguide->GetText())
      {
        SetEpisodeGuide(epguide->GetText());
      }
      else
      {
        std::stringstream stream;
        stream << *epguide;
        m_strEpisodeGuide = stream.str();
      }
    }
  }

  // fanart
  const TiXmlElement *fanart = movie->FirstChildElement("fanart");
  if (fanart)
  {
    // we prioritise mixed-mode nfo's with fanart set
    if (prioritise)
    {
      std::string temp;
      temp << *fanart;
      m_fanart.m_xml = temp+m_fanart.m_xml;
    }
    else
      m_fanart.m_xml << *fanart;
    m_fanart.Unpack();
  }

  // resumePoint
  const TiXmlNode *resume = movie->FirstChild("resume");
  if (resume)
  {
    XMLUtils::GetDouble(resume, "position", m_resumePoint.timeInSeconds);
    XMLUtils::GetDouble(resume, "total", m_resumePoint.totalTimeInSeconds);
    const TiXmlElement *playerstate = resume->FirstChildElement("playerstate");
    if (playerstate)
    {
      const TiXmlElement* state = playerstate->FirstChildElement();
      if (state)
        m_resumePoint.playerState << *state;
    }
  }

  XMLUtils::GetDateTime(movie, "dateadded", m_dateAdded);

  if (XMLUtils::GetString(movie, "originallanguage", value))
    SetOriginalLanguage(value);
}

KODI::MEDIA::TYPE CVideoInfoTag::GetMediaType() const
{
  return KODI::MEDIA::MediaTypeOf(m_type);
}

void CVideoInfoTag::SetMediaType(KODI::MEDIA::TYPE type)
{
  m_type = KODI::MEDIA::NameOf(type);
}

bool CVideoInfoTag::HasStreamDetails() const
{
  return m_streamDetails.HasItems();
}

bool CVideoInfoTag::HasNFOStreamDetails() const
{
  if (!HasStreamDetails())
    return false;

  return m_streamDetails.GetSources() >= CStreamDetail::NFO;
}

bool CVideoInfoTag::HasContentGeometry() const
{
  return m_contentGeometry.HasReading();
}

KODI::VIDEO::GEOMETRY::EffectiveGeometry CVideoInfoTag::ResolveContentGeometry() const
{
  KODI::VIDEO::GEOMETRY::ContentGeometryRecord record{m_contentGeometry.Get()};
  if (!record.HasReading())
    return {};

  const int width{m_streamDetails.GetVideoWidth()};
  const int height{m_streamDetails.GetVideoHeight()};
  if (width <= 0 || height <= 0)
    return {};

  // Neither rotation nor a declaration is applied.
  KODI::VIDEO::GEOMETRY::GeometryInputs inputs;
  inputs.stream = KODI::VIDEO::GEOMETRY::MeasuredStreamGeometry(
      m_streamDetails.GetStereoMode(), static_cast<unsigned int>(width),
      static_cast<unsigned int>(height), m_streamDetails.GetVideoAspect());
  inputs.cached.state = KODI::VIDEO::GEOMETRY::StateOf(record);
  inputs.cached.record = std::move(record);
  inputs.policy = KODI::VIDEO::GEOMETRY::ContentGeometryPolicyFromSettings();
  inputs.atRestAspect = KODI::VIDEO::GEOMETRY::ContentGeometryAtRestFromSettings();

  return KODI::VIDEO::GEOMETRY::ResolveEffectiveGeometry(inputs);
}

bool CVideoInfoTag::IsEmpty() const
{
  return (m_strTitle.empty() &&
          m_strFile.empty() &&
          m_strPath.empty());
}

void CVideoInfoTag::SetDuration(int duration)
{
  m_duration = duration;
}

unsigned int CVideoInfoTag::GetDuration() const
{
  /*
   Prefer the duration from the stream if it isn't too
   small (60%) compared to the duration from the tag.
   */
  unsigned int duration = m_streamDetails.GetVideoDuration();
  if (duration > m_duration * 0.6)
    return duration;

  return m_duration;
}

unsigned int CVideoInfoTag::GetStaticDuration() const
{
  return m_duration;
}

unsigned int CVideoInfoTag::GetDurationFromMinuteString(const std::string &runtime)
{
  auto duration = static_cast<unsigned int>(str2uint64(runtime));
  if (!duration)
  { // failed for some reason, or zero
    duration = static_cast<unsigned int>(std::strtoul(runtime.c_str(), nullptr, 10));
    CLog::LogF(LOGWARNING, "<runtime> should be in minutes. Interpreting '{}' as {} minutes",
               runtime, duration);
  }
  return duration * 60;
}

void CVideoInfoTag::SetBasePath(std::string basePath)
{
  m_basePath = Trim(std::move(basePath));
}

void CVideoInfoTag::SetDirector(std::vector<std::string> director)
{
  m_director = Trim(std::move(director));
}

void CVideoInfoTag::SetWritingCredits(std::vector<std::string> writingCredits)
{
  m_writingCredits = Trim(std::move(writingCredits));
}

void CVideoInfoTag::SetGenre(std::vector<std::string> genre)
{
  m_genre = Trim(std::move(genre));
}

void CVideoInfoTag::SetCountry(std::vector<std::string> country)
{
  m_country = Trim(std::move(country));
}

void CVideoInfoTag::SetTagLine(std::string tagLine)
{
  m_strTagLine = Trim(std::move(tagLine));
}

void CVideoInfoTag::SetPlotOutline(std::string plotOutline)
{
  m_strPlotOutline = Trim(std::move(plotOutline));
}

void CVideoInfoTag::SetTrailer(std::string trailer)
{
  m_strTrailer = Trim(std::move(trailer));
}

void CVideoInfoTag::SetPlot(std::string plot)
{
  m_strPlot = Trim(std::move(plot));
}

void CVideoInfoTag::SetTitle(std::string title)
{
  m_strTitle = Trim(std::move(title));
}

std::string const& CVideoInfoTag::GetTitle() const
{
  return m_strTitle;
}

void CVideoInfoTag::SetSortTitle(std::string sortTitle)
{
  m_strSortTitle = Trim(std::move(sortTitle));
}

void CVideoInfoTag::SetPictureURL(const CScraperUrl& pictureURL)
{
  m_strPictureURL = pictureURL;
}

void CVideoInfoTag::SetRating(float rating, int votes, const std::string& type /* = "" */, bool def /* = false */)
{
  SetRating(CRating(rating, votes), type, def);
}

void CVideoInfoTag::SetRating(CRating rating, const std::string& type /* = "" */, bool def /* = false */)
{
  if (rating.rating <= 0 || rating.rating > 10)
    return;

  if (type.empty())
    m_ratings[m_strDefaultRating] = rating;
  else
  {
    if (def || m_ratings.empty())
      m_strDefaultRating = type;
    m_ratings[type] = rating;
  }
}

void CVideoInfoTag::SetRating(float rating, const std::string& type /* = "" */, bool def /* = false */)
{
  if (rating <= 0 || rating > 10)
    return;

  if (type.empty())
    m_ratings[m_strDefaultRating].rating = rating;
  else
  {
    if (def || m_ratings.empty())
      m_strDefaultRating = type;
    m_ratings[type].rating = rating;
  }
}

void CVideoInfoTag::RemoveRating(const std::string& type)
{
  if (m_ratings.contains(type))
  {
    m_ratings.erase(type);
    if (m_strDefaultRating == type && !m_ratings.empty())
      m_strDefaultRating = m_ratings.begin()->first;
  }
}

void CVideoInfoTag::SetRatings(RatingMap ratings, const std::string& defaultRating /* = "" */)
{
  m_ratings = std::move(ratings);

  if (!defaultRating.empty() && m_ratings.contains(defaultRating))
    m_strDefaultRating = defaultRating;
}

void CVideoInfoTag::SetVotes(int votes, const std::string& type /* = "" */)
{
  if (type.empty())
    m_ratings[m_strDefaultRating].votes = votes;
  else
    m_ratings[type].votes = votes;
}

void CVideoInfoTag::SetPremiered(const CDateTime& premiered)
{
  m_premiered = premiered;
  m_bHasPremiered = premiered.IsValid();
}

void CVideoInfoTag::SetPremieredFromDBDate(const std::string& premieredString)
{
  CDateTime premiered;
  premiered.SetFromDBDate(premieredString);
  SetPremiered(premiered);
}

void CVideoInfoTag::SetYear(int year)
{
  if (year <= 0)
    return;

  m_year = year;
}

void CVideoInfoTag::SetArtist(std::vector<std::string> artist)
{
  m_artist = Trim(std::move(artist));
}

void CVideoInfoTag::SetUniqueIDs(std::map<std::string, std::string, std::less<>> uniqueIDs)
{
  std::erase_if(uniqueIDs, [](const auto& uniqueid)
                { return uniqueid.first.empty() || uniqueid.second.empty(); });

  if (!uniqueIDs.contains(m_strDefaultUniqueID))
  {
    const auto defaultUniqueId = GetUniqueID();
    if (!defaultUniqueId.empty())
      uniqueIDs[m_strDefaultUniqueID] = defaultUniqueId;
  }
  m_uniqueIDs = std::move(uniqueIDs);
}

void CVideoInfoTag::SetSet(std::string_view set)
{
  m_set.SetTitle(set);
}

void CVideoInfoTag::SetSetOverview(std::string_view setOverview)
{
  m_set.SetOverview(setOverview);
}

void CVideoInfoTag::SetTags(std::vector<std::string> tags)
{
  m_tags = Trim(std::move(tags));
}

void CVideoInfoTag::SetFile(std::string file)
{
  m_strFile = Trim(std::move(file));
}

void CVideoInfoTag::SetPath(std::string path)
{
  m_strPath = Trim(std::move(path));
}

void CVideoInfoTag::SetMPAARating(std::string mpaaRating)
{
  m_strMPAARating = Trim(std::move(mpaaRating));
}

void CVideoInfoTag::SetFileNameAndPath(std::string fileNameAndPath)
{
  m_strFileNameAndPath = Trim(std::move(fileNameAndPath));
}

void CVideoInfoTag::SetOriginalTitle(std::string originalTitle)
{
  m_strOriginalTitle = Trim(std::move(originalTitle));
}

bool CVideoInfoTag::SetOriginalLanguage(const std::string& language)
{
  if (language.empty())
  {
    m_originalLanguage = {};
    return true;
  }

  const auto tag = KODI::LANGUAGE::CLanguageTag::TryParse(language);
  if (!tag.has_value())
  {
    CLog::Log(LOGWARNING, "CVideoInfoTag: unknown original language '{}'", language);
    return false;
  }

  m_originalLanguage = *tag;
  return true;
}

void CVideoInfoTag::SetEpisodeGuide(std::string episodeGuide)
{
  if (StringUtils::StartsWith(episodeGuide, "<episodeguide"))
    m_strEpisodeGuide = Trim(std::move(episodeGuide));
  else
    m_strEpisodeGuide =
        StringUtils::Format("<episodeguide>{}</episodeguide>", Trim(std::move(episodeGuide)));
}

void CVideoInfoTag::SetStatus(std::string status)
{
  m_strStatus = Trim(std::move(status));
}

void CVideoInfoTag::SetProductionCode(std::string productionCode)
{
  m_strProductionCode = Trim(std::move(productionCode));
}

void CVideoInfoTag::SetShowTitle(std::string showTitle)
{
  m_strShowTitle = Trim(std::move(showTitle));
}

void CVideoInfoTag::SetStudio(std::vector<std::string> studio)
{
  m_studio = Trim(std::move(studio));
}

void CVideoInfoTag::SetAlbum(std::string album)
{
  m_strAlbum = Trim(std::move(album));
}

void CVideoInfoTag::SetShowLink(std::vector<std::string> showLink)
{
  m_showLink = Trim(std::move(showLink));
}

void CVideoInfoTag::SetUniqueID(std::string_view uniqueid,
                                const std::string& type /* = "" */,
                                bool isDefaultID /* = false */)
{
  if (uniqueid.empty())
    return;

  if (type.empty())
    m_uniqueIDs[m_strDefaultUniqueID] = uniqueid;
  else
  {
    m_uniqueIDs[type] = uniqueid;
    if (isDefaultID)
      m_strDefaultUniqueID = type;
  }
}

void CVideoInfoTag::RemoveUniqueID(const std::string& type)
{
  if (m_uniqueIDs.contains(type))
    m_uniqueIDs.erase(type);
}

void CVideoInfoTag::SetSeasons(std::map<int, SeasonAttributes> seasons)
{
  m_seasons = std::move(seasons);
}

void CVideoInfoTag::SetUserrating(int userrating)
{
  //This value needs to be between 0-10 - 0 will unset the userrating
  userrating = std::max(userrating, 0);
  userrating = std::min(userrating, 10);

  m_iUserRating = userrating;
}

std::string CVideoInfoTag::Trim(std::string&& value) const
{
  return StringUtils::Trim(value);
}

std::vector<std::string> CVideoInfoTag::Trim(std::vector<std::string>&& items) const
{
  std::ranges::for_each(items, [](std::string& str) { str = StringUtils::Trim(str); });
  return std::move(items);
}

int CVideoInfoTag::GetPlayCount() const
{
  return IsPlayCountSet() ? m_playCount : 0;
}

bool CVideoInfoTag::SetPlayCount(int count)
{
  m_playCount = count;
  return true;
}

bool CVideoInfoTag::IncrementPlayCount()
{
  if (!IsPlayCountSet())
    m_playCount = 0;

  m_playCount++;
  return true;
}

void CVideoInfoTag::ResetPlayCount()
{
  m_playCount = PLAYCOUNT_NOT_SET;
}

bool CVideoInfoTag::IsPlayCountSet() const
{
  return m_playCount != PLAYCOUNT_NOT_SET;
}

CBookmark CVideoInfoTag::GetResumePoint() const
{
  return m_resumePoint;
}

bool CVideoInfoTag::SetResumePoint(const CBookmark &resumePoint)
{
  m_resumePoint = resumePoint;
  return true;
}

bool CVideoInfoTag::SetResumePoint(double timeInSeconds, double totalTimeInSeconds, const std::string &playerState)
{
  CBookmark resumePoint;
  resumePoint.timeInSeconds = timeInSeconds;
  resumePoint.totalTimeInSeconds = totalTimeInSeconds;
  resumePoint.playerState = playerState;
  resumePoint.type = CBookmark::RESUME;

  m_resumePoint = resumePoint;
  return true;
}

void CVideoInfoTag::CAssetInfo::Clear()
{
  m_id = -1;
  m_title.clear();
  m_type = VideoAssetType::UNKNOWN;
}

void CVideoInfoTag::CAssetInfo::Archive(CArchive& ar)
{
  if (ar.IsStoring())
  {
    ar << m_title;
    ar << m_id;
    ar << static_cast<int>(m_type);
  }
  else
  {
    ar >> m_title;
    ar >> m_id;
    int assetType{0};
    ar >> assetType;
    m_type = static_cast<VideoAssetType>(assetType);
  }
}

void CVideoInfoTag::CAssetInfo::Save(tinyxml2::XMLNode* movie) const
{
  XMLUtils::SetString(movie, "videoassettitle", m_title);
  XMLUtils::SetInt(movie, "videoassetid", m_id);
  XMLUtils::SetInt(movie, "videoassettype", static_cast<int>(m_type));
}

void CVideoInfoTag::CAssetInfo::ParseNative(const TiXmlElement* movie)
{
  std::string value;
  if (XMLUtils::GetString(movie, "videoassettitle", value))
    m_title = value;

  m_id = VIDEO_VERSION_ID_BEGIN;
  XMLUtils::GetInt(movie, "videoassetid", m_id);

  int assetType{-1};
  XMLUtils::GetInt(movie, "videoassettype", assetType);
  m_type = static_cast<VideoAssetType>(assetType);
}

void CVideoInfoTag::CAssetInfo::Merge(const CAssetInfo& other)
{
  if (!other.m_title.empty())
    m_title = other.m_title;
  if (other.m_id >= 0)
    m_id = other.m_id;
  if (other.m_type != VideoAssetType::UNKNOWN)
    m_type = other.m_type;
}

void CVideoInfoTag::CAssetInfo::Serialize(CVariant& value) const
{
  value["videoassettitle"] = m_title;
  value["videoassetid"] = m_id;
  value["videoassettype"] = static_cast<int>(m_type);
}

void CVideoInfoTag::CAssetInfo::SetTitle(const std::string& assetTitle)
{
  std::string title{assetTitle};
  m_title = StringUtils::Trim(title);
}

void CVideoInfoTag::CAssetInfo::SetId(int assetId)
{
  m_id = assetId;
}

void CVideoInfoTag::CAssetInfo::SetType(VideoAssetType assetType)
{
  m_type = assetType;
}

void CVideoInfoTag::SetHasVideoVersions(bool hasVersions)
{
  m_hasVideoVersions = hasVersions;
}

void CVideoInfoTag::SetHasVideoExtras(bool hasExtras)
{
  m_hasVideoExtras = hasExtras;
}

void CVideoInfoTag::SetIsDefaultVideoVersion(bool isDefaultVideoVersion)
{
  m_isDefaultVideoVersion = isDefaultVideoVersion;
}
