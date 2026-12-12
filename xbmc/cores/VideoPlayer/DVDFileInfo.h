/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class CFileItem;
class CDVDDemux;
class CDemuxStreamVideo;
class CStreamDetailVideo;
struct DemuxPacket;
class CStreamDetails;
class CStreamDetailSubtitle;
class CDVDInputStream;
class CTexture;
class CTextureDetails;

class CDVDFileInfo
{
public:
  static std::unique_ptr<CTexture> ExtractThumbToTexture(const CFileItem& fileItem,
                                                         int chapterNumber = 0);

  /*!
   * @brief Can a thumbnail image and file stream details be extracted from this file item?
  */
  static bool CanExtract(const CFileItem& fileItem);

  /*!
   * @brief Is \p path close enough to decode frames from: local, or on the LAN for HTTP and FTP?
  */
  static bool IsExtractableLocation(const std::string& path);

  /*!
   * @brief Probe the file's streams, look for its external subtitles, and store them in its tag
   * @param listingFlags added to the flags the video's folder is listed with to look for subtitles
   * @param[out] probed if given, the file's own streams, without the external subtitles, which
   * another video of the same file (eg. another episode of it) can be given by AddExternalSubtitles()
   * @param fileFlags added to the flags (XFILE::READ_*) the file, and each part of a stack, is
   * opened with
   */
  static bool GetFileStreamDetails(CFileItem* pItem,
                                   int listingFlags = 0,
                                   CStreamDetails* probed = nullptr,
                                   unsigned int fileFlags = 0);

  /*!
   * @brief Store streams probed already in an item's tag, with the item's own external subtitles
   * @param streams the streams of the item's file, as GetFileStreamDetails() probed them
   */
  static void AddExternalSubtitles(CFileItem& item, CStreamDetails streams, int listingFlags = 0);

  /*!
   * @brief Probe the duration of a file
   * @param fileFlags as for GetFileStreamDetails()
   * @note The probe runs on a worker, which is given up on after 30 s, and 5 s on the application
   * thread for the other probes, but not for this one on the application thread: it opens the parts
   * of a stack to play, and playback fails without their durations, so it waits as long as the
   * parts take to open, unless the application stops.
   */
  static bool GetFileDuration(const std::string& path, int& duration, unsigned int fileFlags = 0);

  /*!
   * @brief Set the HDR details of a video stream that its demuxer tells: the HDR type, and the
   * Dolby Vision profile.
   * @return whether a picture of the stream tells more, and is read for it: whether it has HDR10+
   * metadata, and the enhancement layer of Dolby Vision profile 7
   */
  static bool SetStreamHdrDetails(const CDemuxStreamVideo& stream, CStreamDetailVideo& details);

  //! Hands the function it is given a video stream's packets in turn, until that returns false
  using VideoPacketReader = std::function<void(const std::function<bool(const DemuxPacket&)>&)>;

  /*!
   * @brief Set the HDR details of a video stream that its decoded keyframe tells, from the
   * keyframe's packet, without decoding it.
   * @param stream isn't used once the packets are read, which may replace it
   * @param readPackets reads the stream's packets from a keyframe on
   * @return false when the packet doesn't tell, and the keyframe is to be decoded: for Dolby
   * Vision profile 7's enhancement layer, a codec other than HEVC and VP9, or a packet of another
   * picture
   */
  static bool SetPictureHdrDetails(const CDemuxStreamVideo& stream,
                                   const std::string& redactPath,
                                   const VideoPacketReader& readPackets,
                                   CStreamDetailVideo& details);

  /*!
   * @brief Stop the probes for good at shutdown, and wait for the workers to end
   * @return false if workers are still blocked in I/O, which the services they use must outlive
   */
  static bool StopProbes();
  //! Whether StopProbes() left workers blocked in I/O
  static bool ProbesStillBlocked();

private:
  //! \param fileFlags as for GetFileStreamDetails()
  static bool ProbeFileDuration(const std::string& path, int& duration, unsigned int fileFlags);
  static bool ProbeFileStreamDetails(CFileItem* pItem,
                                     int listingFlags,
                                     CStreamDetails* probed,
                                     unsigned int fileFlags);
  static std::unique_ptr<CTexture> ProbeThumbToTexture(const CFileItem& fileItem,
                                                       int chapterNumber);

  static bool DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                     CDVDDemux* pDemux,
                                     CStreamDetails& details,
                                     const std::string& path = "",
                                     unsigned int fileFlags = 0);

  /** \brief Probe the file's internal and external streams and store the info in the StreamDetails parameter.
  *   \param[out] details The file's StreamDetails consisting of internal streams and external subtitle streams.
  */
  static bool DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                     CDVDDemux* pDemuxer,
                                     const std::vector<CStreamDetailSubtitle>& subs,
                                     CStreamDetails& details);

  /** \brief Probe the streams of an external subtitle file and store the info in the StreamDetails parameter.
  *   \param[out] details The external subtitle file's StreamDetails.
  */
  static bool AddExternalSubtitleToDetails(const std::string &path, CStreamDetails &details, const std::string& filename, const std::string& subfilename = "");

  /** \brief Checks external subtitles for a given item and adds any existing ones to the stream details
  *   \param item The video item
  *   \param[out] details The stream details to add the subtitles to
  *   \sa AddExternalSubtitleToDetails
  */
  static void ProcessExternalSubtitles(const CFileItem& item,
                                       CStreamDetails& details,
                                       int listingFlags = 0);
};
