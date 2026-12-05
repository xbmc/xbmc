/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

class CURL;

namespace XFILE
{
class IDirectory;
class IFile;

/*!
 * \brief Create the file object for a url served by platform specific code,
 *        such as local files.
 *
 * Implemented once per platform.
 *
 * \return the file object, or nullptr if the platform has none for the url
 */
IFile* CreatePlatformFile(const CURL& url);

/*!
 * \brief Create the directory object for a url served by platform specific code.
 * \sa CreatePlatformFile
 */
IDirectory* CreatePlatformDirectory(const CURL& url);

/*!
 * \brief Create the file object of the platform's SMB client.
 *
 * Only implemented where HAS_FILESYSTEM_SMB is defined.
 */
IFile* CreateSMBFile();

/*!
 * \brief Create the directory object of the platform's SMB client.
 * \sa CreateSMBFile
 */
IDirectory* CreateSMBDirectory();
} // namespace XFILE
