/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <udfread/blockinput.h>

namespace XFILE
{
class CFile;
}

class CUDFBlockInput
{
public:
  CUDFBlockInput() = default;
  ~CUDFBlockInput() = default;

  //! \brief Reads \p blocks blocks of the image from block \p lba into \p buf, giving the bytes
  //! read, or -1
  using BlockReader = int64_t (*)(XFILE::CFile& file, uint32_t lba, void* buf, uint32_t blocks);

  //! \brief The image \p file, for libudfread to read. \p reader, where given, reads its blocks in
  //! place of a plain read of the file, so that a test can make a read fail or fall short.
  udfread_block_input* GetBlockInput(const std::string& file, BlockReader reader = nullptr);

  //! \brief How many times the image has been read from, so that a read answered from what was
  //! read ahead can be told from one that was not
  size_t Reads() const;

private:
  static int Close(udfread_block_input* bi);
  static uint32_t Size(udfread_block_input* bi);
  static int Read(udfread_block_input* bi, uint32_t lba, void* buf, uint32_t nblocks, int flags);

  //! Blocks of the image read ahead, a window aligned to its size
  struct Window
  {
    uint32_t index{0}; //!< the window's first block, over the size of a window
    uint32_t blocks{0}; //!< fewer than a window's size at the end of the image
    std::vector<uint8_t> data;
  };

  struct UDF_BI
  {
    struct udfread_block_input bi;
    std::shared_ptr<XFILE::CFile> fp{nullptr};
    BlockReader readBlocks{nullptr};
    CCriticalSection lock;

    //! The windows read ahead, the one used most recently first
    std::vector<Window> windows;
    size_t reads{0};
  };

  //! \brief The window \p index of the image, read unless it is held with the block at \p offset
  //! in it, and made the most recently used one. nullptr where it cannot be read.
  static const Window* HoldWindow(UDF_BI& bi, uint32_t index, uint32_t offset);

  std::unique_ptr<UDF_BI> m_bi{nullptr};
};
