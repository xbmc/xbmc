/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IStorageProvider.h"
#include "MediaSource.h" // for std::vector<CMediaSource>
#include "jobs/IJobCallback.h"
#include "storage/discs/IDiscDriveHandler.h"
#include "threads/CriticalSection.h"
#include "utils/DiscsUtils.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class CFileItem;

class CNetworkLocation
{
public:
  CNetworkLocation() { id = 0; }
  int id;
  std::string path;
};

class CMediaManager : public IStorageEventsCallback, public IJobCallback
{
public:
  enum class HasBlurayPlaylist : uint8_t
  {
    YES,
    NO,
    UNKNOWN
  };

  CMediaManager();

  void Initialize();
  void Stop();
  void ScanForPresentMedia();

  void LoadSources();
  bool SaveSources();

  void GetLocalDrives(std::vector<CMediaSource>& localDrives, bool includeQ = true);
  void GetRemovableDrives(std::vector<CMediaSource>& removableDrives);
  bool CanAddLocalDrive();
  //! \sa IStorageProvider::AddLocalDrive
  bool AddLocalDrive(CMediaSource& drive);
  bool CanRemoveLocalDrive(const std::string& path);
  bool RemoveLocalDrive(const std::string& path);
  void GetNetworkLocations(std::vector<CMediaSource>& locations, bool autolocations = true);

  bool AddNetworkLocation(const std::string &path);
  bool HasLocation(const std::string& path) const;
  bool RemoveLocation(const std::string& path);
  bool SetLocationPath(const std::string& oldPath, const std::string& newPath);

  void AddAutoSource(const CMediaSource &share, bool bAutorun=false);
  void RemoveAutoSource(const CMediaSource &share);

#if defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  /*! \brief Build and register an optical-disc auto source for the given device path.
   * Adds the source WITHOUT triggering autorun.
   * \param devicePath The optical drive path (e.g. "D:")
   * \param generation What the drive was on when the caller looked
   * \sa IsDiscCurrent
   */
  void AddOpticalSource(const std::string& devicePath, uint64_t generation);
#endif

  bool IsDiscInDrive(const std::string& devicePath="");
  /*! \brief Whether the disc in a drive is an audio CD
   * \param allowCachedFailure Allow GUI polling to reuse a recent failed TOC read on Windows.
   *        Explicit actions such as ripping must leave this false so they read the disc again.
   * \param polling For GUI polling on Windows - answer from the cache alone while a job reads
   *        the disc
   */
  bool IsAudio(const std::string& devicePath = "",
               bool allowCachedFailure = false,
               bool polling = false);
  bool HasOpticalDrive();
  std::string TranslateDevicePath(const std::string& devicePath, bool bReturnAsDevice=false);
  DriveState GetDriveStatus(const std::string& devicePath = "");

  /*! \brief Forget the disc in a drive and expire its state, so the next query has a job ask the
   * hardware again
   * \param devicePath The optical drive path, empty for every drive
   */
  void ResetDriveCaches(const std::string& devicePath = "");

#if defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  /*! \brief Ask the drive for its state and wait for the answer
   * Blocks for as long as the drive takes, so only from a job.
   * \param devicePath The optical drive path
   * \sa GetDriveStatus
   */
  DriveState GetDriveStatusNow(const std::string& devicePath = "");
#endif

#ifdef HAS_OPTICAL_DRIVE
  /*! \brief Note that the disc in a drive has changed
   * \param devicePath The optical drive path
   * \return The generation the drive is now on
   */
  uint64_t BumpDiscGeneration(const std::string& devicePath);

  /*! \brief The generation a drive is on now, or 0 if nothing has happened to it yet
   * \param devicePath The optical drive path
   */
  uint64_t DiscGeneration(const std::string& devicePath);

  /*! \brief Whether a drive still holds the disc it did when a job was queued
   * Reading a disc takes seconds and a job cannot be cancelled, so one can still be running
   * after its disc has been ejected or swapped. Its findings describe a disc that is no longer
   * there and must not be applied.
   * \param devicePath The optical drive path
   * \param generation The generation the caller was queued on
   */
  bool IsDiscCurrent(const std::string& devicePath, uint64_t generation);
#endif
#ifdef HAS_OPTICAL_DRIVE
  /*! \brief Get the disc TOC, reusing successful reads.
   * \param allowCachedFailure Allow GUI polling to reuse a recent failed read on Windows.
   * \param polling For GUI polling on Windows - answer from the cache alone while a job reads
   *        the disc
   */
  std::shared_ptr<MEDIA_DETECT::CCdInfo> GetCdInfo(const std::string& devicePath = "",
                                                   bool allowCachedFailure = false,
                                                   bool polling = false);
  bool RemoveCdInfo(const std::string& devicePath = "");
  /*! \brief The name to show for the disc in a drive
   * \param polling For GUI polling on Windows - answer from the cache alone while a job reads
   *        the disc
   */
  std::string GetDiskLabel(const std::string& devicePath = "", bool polling = false);
  std::string GetDiskUniqueId(const std::string& devicePath="");
  bool HasMediaBlurayPlaylist(const std::string& devicePath = "");

  //! \brief The playlist last played from a Blu-ray, by the id GetDiskUniqueId gives. Empty if none.
  std::string GetRemovableBlurayPlaylist(const std::string& discId) const;

  /*! \brief Reset flag for removable bluray playlist status
   * This is needed as HasMediaBlurayPlaylist() is called every screen refresh when
   * the disc node is highlighted.
   * It needs to be reset whenever a disc is ejected or played (as a playlist may have been selected).
  */
  void ResetBlurayPlaylistStatus();

  /*! \brief Gets the platform disc drive handler
  * @todo this likely doesn't belong here but in some discsupport component owned by media manager
  * let's keep it here for now
  * \return The platform disc drive handler
  */
  std::shared_ptr<IDiscDriveHandler> GetDiscDriveHandler();

  /*! \brief Whether a file is on the disc in a drive. Only the first drive is known, except on
   * Windows.
   * \param path The path of the file, on the drive or where the disc is mounted
   */
  bool IsOnDrive(const std::string& path);
#endif
  std::string GetDiscPath();
  void SetHasOpticalDrive(bool bstatus);

  bool Eject(const std::string& mountpath);
  /*! \brief Eject or close the tray of an optical drive
   * \param bEject True to eject the tray, false to close it
   * \param devicePath Path of the drive, empty for the first available optical drive
   */
  void EjectTray(bool bEject = true, const std::string& devicePath = "");

  /*! \brief Close the tray of an optical drive
   * \param devicePath Path of the drive, empty for the first available optical drive
   */
  void CloseTray(const std::string& devicePath = "");

  /*! \brief Eject the tray of an optical drive, or close it when already open
   * \param devicePath Path of the drive, empty for the first available optical drive
   */
  void ToggleTray(const std::string& devicePath = "");

  void ProcessEvents();

  std::vector<std::string> GetDiskUsage();

  /*! \brief Callback executed when a new storage device is added
    * \sa IStorageEventsCallback
    * @param device the storage device
  */
  void OnStorageAdded(const MEDIA_DETECT::STORAGE::StorageDevice& device) override;

  /*! \brief Callback executed when a new storage device is safely removed
    * \sa IStorageEventsCallback
    * @param device the storage device
  */
  void OnStorageSafelyRemoved(const MEDIA_DETECT::STORAGE::StorageDevice& device) override;

  /*! \brief Callback executed when a new storage device is unsafely removed
    * \sa IStorageEventsCallback
    * @param device the storage device
  */
  void OnStorageUnsafelyRemoved(const MEDIA_DETECT::STORAGE::StorageDevice& device) override;

  void OnJobComplete(unsigned int jobID, bool success, CJob *job) override { }

  bool playStubFile(const CFileItem& item);

  UTILS::DISCS::DiscInfo GetDiscInfo(const std::string& mediaPath);

protected:
  std::vector<CNetworkLocation> m_locations;

  CCriticalSection m_muAutoSource, m_CritSecStorageProvider;
#ifdef HAS_OPTICAL_DRIVE
  std::map<std::string, std::shared_ptr<MEDIA_DETECT::CCdInfo>> m_mapCdInfo;
#endif
  bool m_bOpticalDrivePresent;
  std::string m_strFirstAvailDrive;

private:
  /*! \brief Loads the addon sources for the different supported browsable addon types
   */
  void LoadAddonSources() const;

  std::unique_ptr<IStorageProvider> m_platformStorage;
#ifdef HAS_OPTICAL_DRIVE
  std::shared_ptr<IDiscDriveHandler> m_platformDiscDriveHander;
#endif

  void RemoveDiscInfo(const std::string& devicePath);

  bool IsOpticalDrivePresent();

  /*! \brief Drop the sources of a disc, leaving what is cached about it alone
   * \param share The source, as AddAutoSource() was given it
   */
  void DeleteAutoSource(const CMediaSource& share);

#ifdef HAS_OPTICAL_DRIVE
  /*! \brief Identify a newly inserted disc and act on it
   * Runs as a job - reading the disc is slow enough to be seen as a GUI freeze if done on the
   * thread OnStorageAdded() is called from.
   * \param device the optical storage device
   * \param generation What the drive was on when the job was queued
   * \sa OnStorageAdded
   */
  void ProcessAddedOpticalDevice(const MEDIA_DETECT::STORAGE::StorageDevice& device,
                                 uint64_t generation);

  /*! \brief Work a drive's tray as a job
   * Both deciding what to do and doing it wait on the drive, so neither can happen on the
   * application thread. \sa EjectTray \sa CloseTray \sa ToggleTray
   * \param devicePath Path of the drive, empty for the first available optical drive
   * \param operation What to ask the handler to do, reporting whether the drive moved
   * \param mayOpen Whether the operation can open the tray, so playback from the disc is stopped
   * and the disc unmounted first
   */
  void OperateTray(const std::string& devicePath,
                   const std::function<bool(IDiscDriveHandler&, const std::string&)>& operation,
                   bool mayOpen);

  /*! \brief Whether the player is playing something from the disc in a drive
   * Only for the application thread, which owns the current item.
   * \param translatedDevicePath The optical drive path, as TranslateDevicePath() returns it
   */
  bool IsPlayingFromDrive(const std::string& translatedDevicePath);

  /*! \brief The paths a disc in a drive has: the drive's, then the disc's mount points
   * \param translatedDevicePath The optical drive path, as TranslateDevicePath() returns it
   */
  std::vector<std::string> GetDrivePaths(const std::string& translatedDevicePath);

  /*! \brief Whether a path is on the disc in a drive
   * \param path A playing item's path or dynamic path
   * \param roots The drive's path, as TranslateDevicePath() returns it, then the disc's mount
   * points
   */
  bool IsPathOnDrive(std::string path, const std::vector<std::string>& roots);

#ifndef TARGET_WINDOWS
  /*! \brief Where the OS has mounted the disc in a drive
   * \param translatedDevicePath The optical drive path, as TranslateDevicePath() returns it
   */
  std::vector<std::string> GetDiscMountPoints(const std::string& translatedDevicePath);
#endif

  /*! \brief The generation of a drive, for a caller already holding m_muAutoSource
   * \param translatedDevicePath The optical drive path, as TranslateDevicePath() returns it
   */
  uint64_t DiscGenerationLocked(const std::string& translatedDevicePath) const;

  std::map<std::string, uint64_t> m_discGeneration;
  /*! Drives whose tray a job is working, guarded by m_muAutoSource */
  std::set<std::string> m_trayBusy;
#endif

  struct DiscInfoCacheEntry
  {
    /*! What the disc reported about itself, exactly as GetDiscInfo() returned it */
    UTILS::DISCS::DiscInfo info;
    /*! The name to show for the disc - info.name, or the volume label if the disc gave none */
    std::string label;
    /*! When the entry must be read again. max() for a disc that did identify itself */
    std::chrono::steady_clock::time_point expires{std::chrono::steady_clock::time_point::max()};
  };

  /*! \brief Read the disc in a drive, answering from the cache whenever it can
   * Reading a disc is slow - it can spin the drive up and, for a Blu-ray, load libaacs - so
   * everything that needs to identify a disc shares the one read.
   * \param mediaPath The drive holding the disc (eg. "D:")
   * \param polling Answer from the cache alone, even when expired, while a job reads the disc
   * \return What the disc reported, and the name to show for it
   */
  DiscInfoCacheEntry GetCachedDiscInfo(const std::string& mediaPath, bool polling = false);
  /*! Disc identity per drive, read from the disc itself - see GetDiskLabel */
  std::map<std::string, DiscInfoCacheEntry> m_mapDiscInfo;
  /*! Removable drives at the last storage change, so a drive that has since gone can be forgotten */
  std::set<std::string> m_removableDrivePaths;
#ifndef TARGET_WINDOWS
  //! The caller holds m_CritSecStorageProvider
  std::set<std::string> GetRemovableDrivePaths() const;
#endif
  uint64_t m_discInfoGeneration{0};
  CCriticalSection m_discInfoSection;
#if defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  friend class TestMediaManager;

  /*! Reads the TOC of the disc in a drive. Replaceable so the cache can be tested without one */
  std::function<std::unique_ptr<MEDIA_DETECT::CCdInfo>(const std::string& devicePath)> m_readToc;
  std::unique_ptr<MEDIA_DETECT::CCdInfo> ReadToc(const std::string& devicePath);
  std::shared_ptr<MEDIA_DETECT::CCdInfo> CacheCdInfo(const std::string& devicePath,
                                                     std::unique_ptr<MEDIA_DETECT::CCdInfo> info,
                                                     uint64_t generation);
  void CacheDiscInfo(const std::string& mediaPath, DiscInfoCacheEntry& entry, uint64_t generation);

  struct DriveStatusCacheEntry
  {
    DriveState state{DriveState::NOT_READY};
    /*! When the entry must be re-probed. Soon for a state that may recover on its own, later for
        a stable one, in case the event that should have announced a change never arrived */
    std::chrono::steady_clock::time_point expires{std::chrono::steady_clock::time_point::max()};
  };
  /*! Last known state of each optical drive, to keep the GUI off the hardware - see GetDriveStatus */
  std::map<std::string, DriveStatusCacheEntry> m_driveStatusCache;
  /*! Last state logged per drive. Deliberately survives ResetDriveCaches() so a re-probe that
      lands on the same state stays quiet - only transitions are logged */
  std::map<std::string, DriveState> m_driveStatusLogged;
  /*! Drives last seen holding a disc, so that the disc going is noticed whatever the probes
      in between answered */
  std::set<std::string> m_discSeen;
  /*! Bumped by every ResetDriveCaches() so a probe that was invalidated while it was in
      flight can discard its now stale result instead of caching it - see RefreshDriveStatus */
  uint64_t m_driveStatusGeneration{0};
  /*! Drives with a probe already queued, so only one job is submitted per drive */
  std::set<std::string> m_refreshingDrives;
  CCriticalSection m_driveStatusSection;

  /*! \brief Ask the drive for its state and cache it, blocking until it answers
   * \param translatedDevicePath The optical drive device path (e.g. "\\\\.\\D:")
   * \return The state the drive reported
   */
  DriveState RefreshDriveStatus(const std::string& translatedDevicePath);
  /*! Drives whose disc yielded no CdInfo, and when to try reading it again. Guarded by
      m_muAutoSource like m_mapCdInfo - see GetCdInfo */
  std::map<std::string, std::chrono::steady_clock::time_point> m_cdInfoUnavailable;
  uint64_t m_cdInfoGeneration{0};
  /*! Drives a job is reading for GUI polling, so only one is submitted per drive. Guarded by
      m_muAutoSource for the TOC and m_discInfoSection for the disc identity */
  std::set<std::string> m_cdInfoFilling;
  std::set<std::string> m_discInfoFilling;
#endif
#ifdef HAVE_LIBBLURAY
  HasBlurayPlaylist m_hasBlurayPlaylist{HasBlurayPlaylist::UNKNOWN};
#endif
};
