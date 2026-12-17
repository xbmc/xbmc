/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/File.h"
#include "filesystem/UDFBlockInput.h"
#include "test/TestUtils.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

#include <gtest/gtest.h>
#include <udfread/udfread.h>

namespace
{
//! The blocks a read of fewer than this many reads ahead, a window of the image aligned to its size
constexpr uint32_t WINDOW_BLOCKS{32};
//! The windows held at once
constexpr uint32_t WINDOWS_HELD{16};
//! More windows than are held, and part of one more
constexpr uint32_t IMAGE_BLOCKS{WINDOW_BLOCKS * (WINDOWS_HELD + 2) + 6};

//! Every byte of a block holds the block's number, so that a block read from the wrong place shows
bool HoldsBlocks(const std::vector<uint8_t>& buf, uint32_t firstBlock, uint32_t blocks)
{
  for (uint32_t block{0}; block < blocks; ++block)
  {
    for (uint32_t byte{0}; byte < UDF_BLOCK_SIZE; ++byte)
    {
      if (buf[block * UDF_BLOCK_SIZE + byte] != static_cast<uint8_t>(firstBlock + block))
        return false;
    }
  }
  return true;
}

class TestUDFBlockInput : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_image = XBMC_CREATETEMPFILE("");
    ASSERT_NE(nullptr, m_image);
    m_image->Close();
    ASSERT_NO_FATAL_FAILURE(WriteBlocks(0, IMAGE_BLOCKS));

    m_blockInput = m_input.GetBlockInput(XBMC_TEMPFILEPATH(m_image));
    ASSERT_NE(nullptr, m_blockInput);
  }

  void TearDown() override
  {
    if (m_blockInput)
      m_blockInput->close(m_blockInput);
    XBMC_DELETETEMPFILE(m_image);
  }

  //! Write blocks from \p first, which is the image's size, to its end, each holding its number
  void WriteBlocks(uint32_t first, uint32_t blocks)
  {
    ASSERT_TRUE(m_image->OpenForWrite(XBMC_TEMPFILEPATH(m_image), first == 0));
    ASSERT_EQ(static_cast<int64_t>(first) * UDF_BLOCK_SIZE, m_image->Seek(0, SEEK_END));
    std::vector<uint8_t> block(UDF_BLOCK_SIZE);
    for (uint32_t i{first}; i < first + blocks; ++i)
    {
      std::ranges::fill(block, static_cast<uint8_t>(i));
      ASSERT_EQ(static_cast<ssize_t>(block.size()), m_image->Write(block.data(), block.size()));
    }
    m_image->Close();
  }

  //! Read blocks and check that each holds what is at that place in the image, and that the image
  //! was read from \p expectedReads times for them
  void ExpectRead(uint32_t lba, uint32_t blocks, int expectedBlocks, size_t expectedReads)
  {
    const size_t before{m_input.Reads()};
    ExpectRead(lba, blocks, expectedBlocks);
    EXPECT_EQ(expectedReads, m_input.Reads() - before)
        << "image reads for " << blocks << " block(s) at " << lba;
  }

  //! Read blocks and check that each holds what is at that place in the image
  void ExpectRead(uint32_t lba, uint32_t blocks, int expectedBlocks)
  {
    std::vector<uint8_t> buf(blocks * UDF_BLOCK_SIZE);
    EXPECT_EQ(expectedBlocks, m_blockInput->read(m_blockInput, lba, buf.data(), blocks, 0))
        << "reading " << blocks << " block(s) at " << lba;
    if (expectedBlocks > 0)
    {
      EXPECT_TRUE(HoldsBlocks(buf, lba, static_cast<uint32_t>(expectedBlocks)))
          << "reading " << blocks << " block(s) at " << lba;
    }
  }

  XFILE::CFile* m_image{nullptr};
  CUDFBlockInput m_input;
  udfread_block_input* m_blockInput{nullptr};
};
} // namespace

TEST_F(TestUDFBlockInput, ReadsEveryBlockInTurn)
{
  for (uint32_t lba{0}; lba < IMAGE_BLOCKS; ++lba)
    ExpectRead(lba, 1, 1, lba % WINDOW_BLOCKS == 0 ? 1 : 0);
}

TEST_F(TestUDFBlockInput, ReadsOutOfOrder)
{
  ExpectRead(50, 1, 1, 1);
  ExpectRead(3, 2, 2, 1);
  ExpectRead(4, 1, 1, 0); // within the blocks just read ahead
  ExpectRead(2, 1, 1, 0); // just before them
  ExpectRead(33, 3, 3, 0); // in the window read first
  ExpectRead(30, 4, 4, 0); // across the two
  ExpectRead(49, 1, 1, 0);
  ExpectRead(95, 2, 2, 2); // across two windows not read yet
}

// As a file's entry and then its data are read, in places of their own
TEST_F(TestUDFBlockInput, ReadsEachOfTwoPlacesReadInTurnOnce)
{
  ExpectRead(3, 1, 1, 1);
  ExpectRead(300, 2, 2, 1);
  for (uint32_t i{1}; i < 10; ++i)
  {
    ExpectRead(3 + i, 1, 1, 0);
    ExpectRead(300 + 2 * i, 2, 2, 0);
  }
}

TEST_F(TestUDFBlockInput, ReadsAgainTheWindowUsedLongestAgoOnceAllAreHeld)
{
  for (uint32_t window{0}; window < WINDOWS_HELD; ++window)
    ExpectRead(window * WINDOW_BLOCKS, 1, 1, 1);

  // Used again, the first window is no longer the one used longest ago, the second is
  ExpectRead(1, 1, 1, 0);
  ExpectRead(WINDOWS_HELD * WINDOW_BLOCKS, 1, 1, 1);
  for (uint32_t window{0}; window <= WINDOWS_HELD; ++window)
  {
    if (window != 1)
      ExpectRead(window * WINDOW_BLOCKS + 2, 1, 1, 0);
  }
  ExpectRead(WINDOW_BLOCKS + 2, 1, 1, 1);
}

TEST_F(TestUDFBlockInput, ReadsLargeReadsDirectly)
{
  ExpectRead(5, 40, 40, 1);
  ExpectRead(6, 1, 1, 1);
  ExpectRead(7, 40, 40, 1);
}

TEST_F(TestUDFBlockInput, ReadsUpToTheEndOfTheImage)
{
  // Running past the end, the last window, being short, is read again for the blocks it lacks
  ExpectRead(IMAGE_BLOCKS - 2, 4, 2, 2);
  ExpectRead(IMAGE_BLOCKS - 1, 1, 1, 0);
  ExpectRead(IMAGE_BLOCKS - 8, 2, 2, 1); // in the last whole window
  // Past the end, the last window is read again, being short
  ExpectRead(IMAGE_BLOCKS, 1, 0, 1);
}

// A window may be cut short by a read error as well as by the end of the image, so a read that runs
// past its last block reads it again for the blocks it lacks. Here the image grows instead.
TEST_F(TestUDFBlockInput, ReadsAWindowCutShortAgainForTheBlocksItLacks)
{
  ExpectRead(IMAGE_BLOCKS - 2, 1, 1, 1);
  ASSERT_NO_FATAL_FAILURE(WriteBlocks(IMAGE_BLOCKS, 4));
  ExpectRead(IMAGE_BLOCKS - 1, 1, 1, 0); // within what the window holds
  ExpectRead(IMAGE_BLOCKS - 2, 4, 4, 1);
  ExpectRead(IMAGE_BLOCKS + 3, 1, 1, 0);
}

// A window that fails, or is cut short, may have done so on blocks not asked for, so the blocks
// asked for are then read on their own. Here the reads the image is given fail its second window
// and cut its third short whenever they are read whole.
TEST_F(TestUDFBlockInput, ReadsTheBlocksAskedForOnTheirOwnWhereAWindowFailsOrIsCutShort)
{
  m_blockInput->close(m_blockInput);
  m_blockInput = m_input.GetBlockInput(
      XBMC_TEMPFILEPATH(m_image),
      [](XFILE::CFile& file, uint32_t lba, void* buf, uint32_t blocks) -> int64_t
      {
        if (blocks == WINDOW_BLOCKS && lba == WINDOW_BLOCKS)
          return -1;
        if (blocks == WINDOW_BLOCKS && lba == 2 * WINDOW_BLOCKS)
          blocks = 2;

        const int64_t pos{static_cast<int64_t>(lba) * UDF_BLOCK_SIZE};
        if (file.Seek(pos, SEEK_SET) != pos)
          return -1;
        return file.Read(buf, static_cast<size_t>(blocks) * UDF_BLOCK_SIZE);
      });
  ASSERT_NE(nullptr, m_blockInput);

  ExpectRead(WINDOW_BLOCKS - 2, 4, 4, 3); // into the window that fails, from its first block
  ExpectRead(WINDOW_BLOCKS + 5, 1, 1, 2); // within it
  ExpectRead(2 * WINDOW_BLOCKS + 1, 3, 3, 3); // past the end of the window cut short
}
