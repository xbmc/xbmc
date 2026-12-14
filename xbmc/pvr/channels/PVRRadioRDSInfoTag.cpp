/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRRadioRDSInfoTag.h"

#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "utils/Archive.h"
#include "utils/CharsetConverter.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

using namespace PVR;

namespace
{
std::string Trim(std::string_view value)
{
  std::string ret{value};
  StringUtils::TrimLeft(ret);
  StringUtils::TrimRight(ret, " \n\r");
  return ret;
}

std::string TrimAndToUTF8(std::string_view value)
{
  std::string ret{Trim(value)};
  CCharsetConverter::unknownToUTF8(ret);
  return ret;
}
} // unnamed namespace

CPVRRadioRDSInfoTag::CPVRRadioRDSInfoTag()
{
  Clear();
}

void CPVRRadioRDSInfoTag::Serialize(CVariant& value) const
{
  std::unique_lock lock(m_critSection);

  value["strLanguage"] = m_language.ToString();
  value["strCountry"] = m_territory.ToString();
  value["strTitle"] = m_strTitle;
  value["strBand"] = m_strBand;
  value["strArtist"] = m_strArtist;
  value["strComposer"] = m_strComposer;
  value["strConductor"] = m_strConductor;
  value["strAlbum"] = m_strAlbum;
  value["iAlbumTracknumber"] = m_iAlbumTracknumber;
  value["strProgStation"] = m_strProgStation;
  value["strProgStyle"] = m_strProgStyle;
  value["strProgHost"] = m_strProgHost;
  value["strProgWebsite"] = m_strProgWebsite;
  value["strProgNow"] = m_strProgNow;
  value["strProgNext"] = m_strProgNext;
  value["strPhoneHotline"] = m_strPhoneHotline;
  value["strEMailHotline"] = m_strEMailHotline;
  value["strPhoneStudio"] = m_strPhoneStudio;
  value["strEMailStudio"] = m_strEMailStudio;
  value["strSMSStudio"] = m_strSMSStudio;
  value["strRadioStyle"] = m_strRadioStyle;
}

void CPVRRadioRDSInfoTag::Archive(CArchive& ar)
{
  std::unique_lock lock(m_critSection);

  if (ar.IsStoring())
  {
    ar << m_language.ToString();
    ar << m_territory.ToString();
    ar << m_strTitle;
    ar << m_strBand;
    ar << m_strArtist;
    ar << m_strComposer;
    ar << m_strConductor;
    ar << m_strAlbum;
    ar << m_iAlbumTracknumber;
    ar << m_strProgStation;
    ar << m_strProgStyle;
    ar << m_strProgHost;
    ar << m_strProgWebsite;
    ar << m_strProgNow;
    ar << m_strProgNext;
    ar << m_strPhoneHotline;
    ar << m_strEMailHotline;
    ar << m_strPhoneStudio;
    ar << m_strEMailStudio;
    ar << m_strSMSStudio;
    ar << m_strRadioStyle;
  }
  else
  {
    std::string language;
    ar >> language;
    m_language = KODI::LANGUAGE::CLanguageTag::Parse(language);
    std::string territory;
    ar >> territory;
    m_territory = KODI::LANGUAGE::CTerritory::FromCode(territory);
    ar >> m_strTitle;
    ar >> m_strBand;
    ar >> m_strArtist;
    ar >> m_strComposer;
    ar >> m_strConductor;
    ar >> m_strAlbum;
    ar >> m_iAlbumTracknumber;
    ar >> m_strProgStation;
    ar >> m_strProgStyle;
    ar >> m_strProgHost;
    ar >> m_strProgWebsite;
    ar >> m_strProgNow;
    ar >> m_strProgNext;
    ar >> m_strPhoneHotline;
    ar >> m_strEMailHotline;
    ar >> m_strPhoneStudio;
    ar >> m_strEMailStudio;
    ar >> m_strSMSStudio;
    ar >> m_strRadioStyle;
  }
}

bool CPVRRadioRDSInfoTag::operator==(const CPVRRadioRDSInfoTag& right) const
{
  if (this == &right)
    return true;

  std::unique_lock lock(m_critSection);
  return (
      m_language == right.m_language && m_territory == right.m_territory &&
      m_strTitle == right.m_strTitle && m_strBand == right.m_strBand &&
      m_strArtist == right.m_strArtist && m_strComposer == right.m_strComposer &&
      m_strConductor == right.m_strConductor && m_strAlbum == right.m_strAlbum &&
      m_iAlbumTracknumber == right.m_iAlbumTracknumber && m_strInfoNews == right.m_strInfoNews &&
      m_strInfoNewsLocal == right.m_strInfoNewsLocal && m_strInfoSport == right.m_strInfoSport &&
      m_strInfoStock == right.m_strInfoStock && m_strInfoWeather == right.m_strInfoWeather &&
      m_strInfoLottery == right.m_strInfoLottery && m_strInfoOther == right.m_strInfoOther &&
      m_strProgStyle == right.m_strProgStyle && m_strProgHost == right.m_strProgHost &&
      m_strProgStation == right.m_strProgStation && m_strProgWebsite == right.m_strProgWebsite &&
      m_strProgNow == right.m_strProgNow && m_strProgNext == right.m_strProgNext &&
      m_strPhoneHotline == right.m_strPhoneHotline &&
      m_strEMailHotline == right.m_strEMailHotline && m_strPhoneStudio == right.m_strPhoneStudio &&
      m_strEMailStudio == right.m_strEMailStudio && m_strSMSStudio == right.m_strSMSStudio &&
      m_strRadioStyle == right.m_strRadioStyle && m_strInfoHoroscope == right.m_strInfoHoroscope &&
      m_strInfoCinema == right.m_strInfoCinema && m_strComment == right.m_strComment &&
      m_strEditorialStaff == right.m_strEditorialStaff && m_strRadioText == right.m_strRadioText &&
      m_strProgramServiceText == right.m_strProgramServiceText &&
      m_strProgramServiceLine0 == right.m_strProgramServiceLine0 &&
      m_strProgramServiceLine1 == right.m_strProgramServiceLine1 &&
      m_bHaveRadioText == right.m_bHaveRadioText &&
      m_bHaveRadioTextPlus == right.m_bHaveRadioTextPlus);
}

void CPVRRadioRDSInfoTag::Clear()
{
  std::unique_lock lock(m_critSection);

  m_RDS_SpeechActive = false;

  ResetSongInformation();

  m_language = {};
  m_territory = {};
  m_strComment.erase();
  m_strInfoNews.Clear();
  m_strInfoNewsLocal.Clear();
  m_strInfoSport.Clear();
  m_strInfoStock.Clear();
  m_strInfoWeather.Clear();
  m_strInfoLottery.Clear();
  m_strInfoOther.Clear();
  m_strInfoHoroscope.Clear();
  m_strInfoCinema.Clear();
  m_strProgStyle.erase();
  m_strProgHost.erase();
  m_strProgStation.erase();
  m_strProgWebsite.erase();
  m_strPhoneHotline.erase();
  m_strEMailHotline.erase();
  m_strPhoneStudio.erase();
  m_strEMailStudio.erase();
  m_strSMSStudio.erase();
  m_strRadioStyle = "unknown";
  m_strEditorialStaff.Clear();
  m_strRadioText.Clear();
  m_strProgramServiceText.Clear();
  m_strProgramServiceLine0.erase();
  m_strProgramServiceLine1.erase();

  m_bHaveRadioText = false;
  m_bHaveRadioTextPlus = false;
}

void CPVRRadioRDSInfoTag::ResetSongInformation()
{
  std::unique_lock lock(m_critSection);

  m_strTitle.erase();
  m_strBand.erase();
  m_strArtist.erase();
  m_strComposer.erase();
  m_strConductor.erase();
  m_strAlbum.erase();
  m_iAlbumTracknumber = 0;
}

void CPVRRadioRDSInfoTag::SetSpeechActive(bool active)
{
  std::unique_lock lock(m_critSection);
  m_RDS_SpeechActive = active;
}

void CPVRRadioRDSInfoTag::SetLanguage(const KODI::LANGUAGE::CLanguageTag& language)
{
  std::unique_lock lock(m_critSection);
  m_language = language;
}

KODI::LANGUAGE::CLanguageTag CPVRRadioRDSInfoTag::GetLanguage() const
{
  // By value: a reference would outlive the lock that guards the member it names
  std::unique_lock lock(m_critSection);
  return m_language;
}

void CPVRRadioRDSInfoTag::SetCountry(const KODI::LANGUAGE::CTerritory& territory)
{
  std::unique_lock lock(m_critSection);
  m_territory = territory;
}

KODI::LANGUAGE::CTerritory CPVRRadioRDSInfoTag::GetCountry() const
{
  // By value: a reference would outlive the lock that guards the member it names
  std::unique_lock lock(m_critSection);
  return m_territory;
}

void CPVRRadioRDSInfoTag::SetTitle(const std::string& strTitle)
{
  std::unique_lock lock(m_critSection);
  m_strTitle = Trim(strTitle);
}

void CPVRRadioRDSInfoTag::SetArtist(const std::string& strArtist)
{
  std::unique_lock lock(m_critSection);
  m_strArtist = Trim(strArtist);
}

void CPVRRadioRDSInfoTag::SetBand(const std::string& strBand)
{
  std::unique_lock lock(m_critSection);
  m_strBand = TrimAndToUTF8(strBand);
}

void CPVRRadioRDSInfoTag::SetComposer(const std::string& strComposer)
{
  std::unique_lock lock(m_critSection);
  m_strComposer = TrimAndToUTF8(strComposer);
}

void CPVRRadioRDSInfoTag::SetConductor(const std::string& strConductor)
{
  std::unique_lock lock(m_critSection);
  m_strConductor = TrimAndToUTF8(strConductor);
}

void CPVRRadioRDSInfoTag::SetAlbum(const std::string& strAlbum)
{
  std::unique_lock lock(m_critSection);
  m_strAlbum = TrimAndToUTF8(strAlbum);
}

void CPVRRadioRDSInfoTag::SetAlbumTrackNumber(int track)
{
  std::unique_lock lock(m_critSection);
  m_iAlbumTracknumber = track;
}

void CPVRRadioRDSInfoTag::SetComment(const std::string& strComment)
{
  std::unique_lock lock(m_critSection);
  m_strComment = TrimAndToUTF8(strComment);
}

const std::string& CPVRRadioRDSInfoTag::GetTitle() const
{
  std::unique_lock lock(m_critSection);
  return m_strTitle;
}

const std::string& CPVRRadioRDSInfoTag::GetArtist() const
{
  std::unique_lock lock(m_critSection);
  return m_strArtist;
}

const std::string& CPVRRadioRDSInfoTag::GetBand() const
{
  std::unique_lock lock(m_critSection);
  return m_strBand;
}

const std::string& CPVRRadioRDSInfoTag::GetComposer() const
{
  std::unique_lock lock(m_critSection);
  return m_strComposer;
}

const std::string& CPVRRadioRDSInfoTag::GetConductor() const
{
  std::unique_lock lock(m_critSection);
  return m_strConductor;
}

const std::string& CPVRRadioRDSInfoTag::GetAlbum() const
{
  std::unique_lock lock(m_critSection);
  return m_strAlbum;
}

int CPVRRadioRDSInfoTag::GetAlbumTrackNumber() const
{
  std::unique_lock lock(m_critSection);
  return m_iAlbumTracknumber;
}

const std::string& CPVRRadioRDSInfoTag::GetComment() const
{
  std::unique_lock lock(m_critSection);
  return m_strComment;
}

void CPVRRadioRDSInfoTag::SetInfoNews(const std::string& strNews)
{
  std::unique_lock lock(m_critSection);
  m_strInfoNews.Add(strNews);
}

std::string CPVRRadioRDSInfoTag::GetInfoNews() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoNews.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoNewsLocal(const std::string& strNews)
{
  std::unique_lock lock(m_critSection);
  m_strInfoNewsLocal.Add(strNews);
}

std::string CPVRRadioRDSInfoTag::GetInfoNewsLocal() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoNewsLocal.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoSport(const std::string& strSport)
{
  std::unique_lock lock(m_critSection);
  m_strInfoSport.Add(strSport);
}

std::string CPVRRadioRDSInfoTag::GetInfoSport() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoSport.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoStock(const std::string& strStock)
{
  std::unique_lock lock(m_critSection);
  m_strInfoStock.Add(strStock);
}

std::string CPVRRadioRDSInfoTag::GetInfoStock() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoStock.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoWeather(const std::string& strWeather)
{
  std::unique_lock lock(m_critSection);
  m_strInfoWeather.Add(strWeather);
}

std::string CPVRRadioRDSInfoTag::GetInfoWeather() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoWeather.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoLottery(const std::string& strLottery)
{
  std::unique_lock lock(m_critSection);
  m_strInfoLottery.Add(strLottery);
}

std::string CPVRRadioRDSInfoTag::GetInfoLottery() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoLottery.GetText();
}

void CPVRRadioRDSInfoTag::SetEditorialStaff(const std::string& strEditorialStaff)
{
  std::unique_lock lock(m_critSection);
  m_strEditorialStaff.Add(strEditorialStaff);
}

std::string CPVRRadioRDSInfoTag::GetEditorialStaff() const
{
  std::unique_lock lock(m_critSection);
  return m_strEditorialStaff.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoHoroscope(const std::string& strHoroscope)
{
  std::unique_lock lock(m_critSection);
  m_strInfoHoroscope.Add(strHoroscope);
}

std::string CPVRRadioRDSInfoTag::GetInfoHoroscope() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoHoroscope.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoCinema(const std::string& strCinema)
{
  std::unique_lock lock(m_critSection);
  m_strInfoCinema.Add(strCinema);
}

std::string CPVRRadioRDSInfoTag::GetInfoCinema() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoCinema.GetText();
}

void CPVRRadioRDSInfoTag::SetInfoOther(const std::string& strOther)
{
  std::unique_lock lock(m_critSection);
  m_strInfoOther.Add(strOther);
}

std::string CPVRRadioRDSInfoTag::GetInfoOther() const
{
  std::unique_lock lock(m_critSection);
  return m_strInfoOther.GetText();
}

void CPVRRadioRDSInfoTag::SetProgStation(const std::string& strProgStation)
{
  std::unique_lock lock(m_critSection);
  m_strProgStation = TrimAndToUTF8(strProgStation);
}

void CPVRRadioRDSInfoTag::SetProgHost(const std::string& strProgHost)
{
  std::unique_lock lock(m_critSection);
  m_strProgHost = TrimAndToUTF8(strProgHost);
}

void CPVRRadioRDSInfoTag::SetProgStyle(const std::string& strProgStyle)
{
  std::unique_lock lock(m_critSection);
  m_strProgStyle = TrimAndToUTF8(strProgStyle);
}

void CPVRRadioRDSInfoTag::SetProgWebsite(const std::string& strWebsite)
{
  std::unique_lock lock(m_critSection);
  m_strProgWebsite = TrimAndToUTF8(strWebsite);
}

void CPVRRadioRDSInfoTag::SetProgNow(const std::string& strNow)
{
  std::unique_lock lock(m_critSection);
  m_strProgNow = TrimAndToUTF8(strNow);
}

void CPVRRadioRDSInfoTag::SetProgNext(const std::string& strNext)
{
  std::unique_lock lock(m_critSection);
  m_strProgNext = TrimAndToUTF8(strNext);
}

void CPVRRadioRDSInfoTag::SetPhoneHotline(const std::string& strHotline)
{
  std::unique_lock lock(m_critSection);
  m_strPhoneHotline = TrimAndToUTF8(strHotline);
}

void CPVRRadioRDSInfoTag::SetEMailHotline(const std::string& strHotline)
{
  std::unique_lock lock(m_critSection);
  m_strEMailHotline = TrimAndToUTF8(strHotline);
}

void CPVRRadioRDSInfoTag::SetPhoneStudio(const std::string& strPhone)
{
  std::unique_lock lock(m_critSection);
  m_strPhoneStudio = TrimAndToUTF8(strPhone);
}

void CPVRRadioRDSInfoTag::SetEMailStudio(const std::string& strEMail)
{
  std::unique_lock lock(m_critSection);
  m_strEMailStudio = TrimAndToUTF8(strEMail);
}

void CPVRRadioRDSInfoTag::SetSMSStudio(const std::string& strSMS)
{
  std::unique_lock lock(m_critSection);
  m_strSMSStudio = TrimAndToUTF8(strSMS);
}

const std::string& CPVRRadioRDSInfoTag::GetProgStyle() const
{
  std::unique_lock lock(m_critSection);
  return m_strProgStyle;
}

const std::string& CPVRRadioRDSInfoTag::GetProgHost() const
{
  std::unique_lock lock(m_critSection);
  return m_strProgHost;
}

const std::string& CPVRRadioRDSInfoTag::GetProgStation() const
{
  std::unique_lock lock(m_critSection);
  return m_strProgStation;
}

const std::string& CPVRRadioRDSInfoTag::GetProgWebsite() const
{
  std::unique_lock lock(m_critSection);
  return m_strProgWebsite;
}

const std::string& CPVRRadioRDSInfoTag::GetProgNow() const
{
  std::unique_lock lock(m_critSection);
  return m_strProgNow;
}

const std::string& CPVRRadioRDSInfoTag::GetProgNext() const
{
  std::unique_lock lock(m_critSection);
  return m_strProgNext;
}

const std::string& CPVRRadioRDSInfoTag::GetPhoneHotline() const
{
  std::unique_lock lock(m_critSection);
  return m_strPhoneHotline;
}

const std::string& CPVRRadioRDSInfoTag::GetEMailHotline() const
{
  std::unique_lock lock(m_critSection);
  return m_strEMailHotline;
}

const std::string& CPVRRadioRDSInfoTag::GetPhoneStudio() const
{
  std::unique_lock lock(m_critSection);
  return m_strPhoneStudio;
}

const std::string& CPVRRadioRDSInfoTag::GetEMailStudio() const
{
  std::unique_lock lock(m_critSection);
  return m_strEMailStudio;
}

const std::string& CPVRRadioRDSInfoTag::GetSMSStudio() const
{
  std::unique_lock lock(m_critSection);
  return m_strSMSStudio;
}

void CPVRRadioRDSInfoTag::SetRadioStyle(std::string_view style)
{
  std::unique_lock lock(m_critSection);
  m_strRadioStyle = style;
}

std::string CPVRRadioRDSInfoTag::GetRadioStyle() const
{
  std::unique_lock lock(m_critSection);
  return m_strRadioStyle;
}

void CPVRRadioRDSInfoTag::SetRadioText(const std::string& strRadioText)
{
  std::unique_lock lock(m_critSection);
  m_strRadioText.Add(strRadioText);
}

std::string CPVRRadioRDSInfoTag::GetRadioText(unsigned int line) const
{
  std::unique_lock lock(m_critSection);

  if (m_strRadioText.Size() > 0)
  {
    return m_strRadioText.GetLine(line);
  }
  else if (line == 0)
  {
    return m_strProgramServiceLine0;
  }
  else if (line == 1)
  {
    return m_strProgramServiceLine1;
  }
  return {};
}

void CPVRRadioRDSInfoTag::SetProgramServiceText(const std::string& strPSText)
{
  std::unique_lock lock(m_critSection);
  m_strProgramServiceText.Add(strPSText);

  m_strProgramServiceLine0.erase();
  for (size_t i = m_strProgramServiceText.MaxSize() / 2 + 1; i < m_strProgramServiceText.MaxSize();
       ++i)
  {
    m_strProgramServiceLine0 += m_strProgramServiceText.GetLine(i);
    m_strProgramServiceLine0 += ' ';
  }

  m_strProgramServiceLine1.erase();
  for (size_t i = 0; i < m_strProgramServiceText.MaxSize() / 2; ++i)
  {
    m_strProgramServiceLine1 += m_strProgramServiceText.GetLine(i);
    m_strProgramServiceLine1 += ' ';
  }
}

void CPVRRadioRDSInfoTag::SetPlayingRadioText(bool yesNo)
{
  std::unique_lock lock(m_critSection);
  m_bHaveRadioText = yesNo;
}

bool CPVRRadioRDSInfoTag::IsPlayingRadioText() const
{
  std::unique_lock lock(m_critSection);
  return m_bHaveRadioText;
}

void CPVRRadioRDSInfoTag::SetPlayingRadioTextPlus(bool yesNo)
{
  std::unique_lock lock(m_critSection);
  m_bHaveRadioTextPlus = yesNo;
}

bool CPVRRadioRDSInfoTag::IsPlayingRadioTextPlus() const
{
  std::unique_lock lock(m_critSection);
  return m_bHaveRadioTextPlus;
}

bool CPVRRadioRDSInfoTag::Info::operator==(const CPVRRadioRDSInfoTag::Info& right) const
{
  if (this == &right)
    return true;

  return (m_infoText == right.m_infoText && m_data == right.m_data &&
          m_maxSize == right.m_maxSize && m_prependData == right.m_prependData);
}

void CPVRRadioRDSInfoTag::Info::Clear()
{
  m_data.clear();
  m_infoText.clear();
}

void CPVRRadioRDSInfoTag::Info::Add(const std::string& text)
{
  std::string tmp{TrimAndToUTF8(text)};
  const auto it = std::ranges::find(m_data, tmp);
  if (it != m_data.cend())
  {
    // Stations alternate their radio text (song title, station slogan, ...): a text sent again is
    // the current one again, so a newest-first list moves it to the front.
    if (!m_prependData || it == m_data.cbegin())
      return;

    m_data.erase(it);
  }
  else if (m_data.size() >= m_maxSize)
  {
    if (m_prependData)
      m_data.pop_back();
    else
      m_data.pop_front();
  }

  if (m_prependData)
    m_data.emplace_front(std::move(tmp));
  else
    m_data.emplace_back(std::move(tmp));

  m_infoText.clear();
  for (const std::string& data : m_data)
  {
    m_infoText += data;
    m_infoText += '\n';
  }

  // send a message to all windows to tell them to update the radiotext
  CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_RADIOTEXT);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}
