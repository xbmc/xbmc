/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "UDFBlockInput.h"

#include "filesystem/File.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>

#include <udfread/udfread.h>

namespace
{
//! Blocks read at once for a smaller read: the window of the image, aligned to that many blocks,
//! that holds them. The structures of a disc (descriptors, file entries, directories, playlists)
//! mostly lie close together, and every read is a round trip when the image is on a network
//! share, so the reads that follow are mostly answered from memory.
constexpr uint32_t READ_AHEAD_BLOCKS{32};

//! Windows kept, those used longest ago dropped first. Opening a file reads its file entry, in
//! the volume's metadata, and then its data, elsewhere, and a disc's playlists, clip information
//! and indexes lie in places of their own, so a single window would be read again and again.
constexpr size_t READ_AHEAD_WINDOWS{16};

int64_t ReadBlocks(XFILE::CFile& file, uint32_t lba, void* buf, uint32_t blocks)
{
  const int64_t pos{static_cast<int64_t>(lba) * UDF_BLOCK_SIZE};
  if (file.Seek(pos, SEEK_SET) != pos)
    return -1;

  return file.Read(buf, static_cast<size_t>(blocks) * UDF_BLOCK_SIZE);
}
} // namespace

int CUDFBlockInput::Close(udfread_block_input* bi)
{
  auto m_bi = reinterpret_cast<UDF_BI*>(bi);

  m_bi->fp->Close();

  return 0;
}

uint32_t CUDFBlockInput::Size(udfread_block_input* bi)
{
  auto m_bi = reinterpret_cast<UDF_BI*>(bi);

  return static_cast<uint32_t>(m_bi->fp->GetLength() / UDF_BLOCK_SIZE);
}

const CUDFBlockInput::Window* CUDFBlockInput::HoldWindow(UDF_BI& bi,
                                                         uint32_t index,
                                                         uint32_t offset)
{
  auto& windows{bi.windows};
  auto it{std::ranges::find(windows, index, &Window::index)};
  // A window cut short is read again for the blocks it lacks, as it may have been cut short by an
  // error rather than by the end of the image
  if (it == windows.end() || offset >= it->blocks)
  {
    if (it == windows.end())
    {
      // Kept apart from those already held until all of them are, the one used longest ago then
      // taken over
      if (windows.size() < READ_AHEAD_WINDOWS)
        windows.emplace_back();
      it = std::prev(windows.end());
    }

    it->data.resize(static_cast<size_t>(READ_AHEAD_BLOCKS) * UDF_BLOCK_SIZE);
    ++bi.reads;
    const int64_t read{
        bi.readBlocks(*bi.fp, index * READ_AHEAD_BLOCKS, it->data.data(), READ_AHEAD_BLOCKS)};
    if (read < 0)
    {
      windows.erase(it);
      return nullptr;
    }
    it->index = index;
    it->blocks = static_cast<uint32_t>(read / UDF_BLOCK_SIZE);
  }

  std::rotate(windows.begin(), it, std::next(it));
  return &windows.front();
}

int CUDFBlockInput::Read(
    udfread_block_input* bi, uint32_t lba, void* buf, uint32_t blocks, int flags)
{
  auto m_bi = reinterpret_cast<UDF_BI*>(bi);
  std::unique_lock lock(m_bi->lock);

  // A large read gains nothing from reading ahead
  if (blocks >= READ_AHEAD_BLOCKS)
  {
    ++m_bi->reads;
    const int64_t read{m_bi->readBlocks(*m_bi->fp, lba, buf, blocks)};
    if (read > 0)
      return static_cast<int>(read / UDF_BLOCK_SIZE);

    return static_cast<int>(read);
  }

  // A smaller read takes the blocks from the one or two windows holding them. One that runs past
  // the last block of a window cut short asks for that window again, which reads it again.
  uint32_t copied{0};
  while (copied < blocks)
  {
    const uint32_t block{lba + copied};
    const uint32_t offset{block % READ_AHEAD_BLOCKS};
    const Window* window{HoldWindow(*m_bi, block / READ_AHEAD_BLOCKS, offset)};
    // A window that failed, or ends before a block the image has, may have failed on one of its
    // blocks not asked for, before or after them: the blocks asked for are read on their own
    if ((!window || offset >= window->blocks) &&
        int64_t{block} * UDF_BLOCK_SIZE < m_bi->fp->GetLength())
    {
      ++m_bi->reads;
      void* const rest{static_cast<uint8_t*>(buf) + static_cast<size_t>(copied) * UDF_BLOCK_SIZE};
      const int64_t read{m_bi->readBlocks(*m_bi->fp, block, rest, blocks - copied)};
      if (read < 0)
        return copied > 0 ? static_cast<int>(copied) : -1;
      return static_cast<int>(copied + static_cast<uint32_t>(read / UDF_BLOCK_SIZE));
    }
    if (!window)
      return copied > 0 ? static_cast<int>(copied) : -1;

    // Fewer blocks than asked for are available at the end of the image
    if (offset >= window->blocks)
      break;
    const uint32_t available{std::min(blocks - copied, window->blocks - offset)};
    std::memcpy(static_cast<uint8_t*>(buf) + static_cast<size_t>(copied) * UDF_BLOCK_SIZE,
                window->data.data() + static_cast<size_t>(offset) * UDF_BLOCK_SIZE,
                static_cast<size_t>(available) * UDF_BLOCK_SIZE);
    copied += available;
  }

  return static_cast<int>(copied);
}

size_t CUDFBlockInput::Reads() const
{
  if (!m_bi)
    return 0;

  std::unique_lock lock(m_bi->lock);
  return m_bi->reads;
}

udfread_block_input* CUDFBlockInput::GetBlockInput(const std::string& file, BlockReader reader)
{
  auto fp = std::make_shared<XFILE::CFile>();

  if (fp->Open(file))
  {
    m_bi = std::make_unique<UDF_BI>();
    if (m_bi)
    {
      m_bi->fp = fp;
      m_bi->readBlocks = reader ? reader : ReadBlocks;
      m_bi->bi.close = CUDFBlockInput::Close;
      m_bi->bi.read = CUDFBlockInput::Read;
      m_bi->bi.size = CUDFBlockInput::Size;

      return &m_bi->bi;
    }

    fp->Close();
  }

  return nullptr;
}
