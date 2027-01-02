/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CencBoxes.h"

#include <algorithm>
#include <cstring>
#include <string_view>

namespace
{
uint32_t Read32(const std::vector<uint8_t>& b, size_t pos)
{
  return (uint32_t{b[pos]} << 24) | (uint32_t{b[pos + 1]} << 16) | (uint32_t{b[pos + 2]} << 8) |
         b[pos + 3];
}

void Write32(std::vector<uint8_t>& b, size_t pos, uint32_t value)
{
  b[pos] = static_cast<uint8_t>(value >> 24);
  b[pos + 1] = static_cast<uint8_t>(value >> 16);
  b[pos + 2] = static_cast<uint8_t>(value >> 8);
  b[pos + 3] = static_cast<uint8_t>(value);
}

void Put32(std::vector<uint8_t>& b, uint32_t value)
{
  b.resize(b.size() + 4);
  Write32(b, b.size() - 4, value);
}

void Put16(std::vector<uint8_t>& b, uint16_t value)
{
  b.push_back(static_cast<uint8_t>(value >> 8));
  b.push_back(static_cast<uint8_t>(value));
}

void PutType(std::vector<uint8_t>& b, std::string_view type)
{
  b.insert(b.end(), type.begin(), type.end());
}

bool IsType(const std::vector<uint8_t>& b, size_t pos, std::string_view type)
{
  return std::memcmp(b.data() + pos + 4, type.data(), 4) == 0;
}

// Starts a box and returns where its size goes.
size_t Begin(std::vector<uint8_t>& b, std::string_view type)
{
  const size_t start = b.size();
  Put32(b, 0);
  PutType(b, type);
  return start;
}

void End(std::vector<uint8_t>& b, size_t start)
{
  Write32(b, start, static_cast<uint32_t>(b.size() - start));
}

// Finds a child box of [begin, end); returns end if there is none.
size_t Find(const std::vector<uint8_t>& b, size_t begin, size_t end, std::string_view type)
{
  size_t pos = begin;
  while (pos + 8 <= end)
  {
    const uint32_t size = Read32(b, pos);
    if (size < 8 || pos + size > end)
      return end;
    if (IsType(b, pos, type))
      return pos;
    pos += size;
  }
  return end;
}

constexpr uint8_t IV_SIZE = 16;
// An index above this one counts in the sgpd box of the fragment itself.
constexpr uint32_t FRAGMENT_GROUPS = 0x10000;

uint8_t Pattern(const CENC::SampleInfo& sample)
{
  return static_cast<uint8_t>((sample.cryptBlocks << 4) | (sample.skipBlocks & 0x0F));
}

// Whether a sample is protected the way the track says.
bool IsDefault(const CENC::SampleInfo& sample, const CENC::SampleInfo& track)
{
  if (!sample.encrypted || sample.cbcs != track.cbcs || sample.kid != track.kid)
    return false;
  return !sample.cbcs || (Pattern(sample) == Pattern(track) && sample.iv == track.iv);
}

std::vector<uint8_t> Sinf(const uint8_t* format, const CENC::SampleInfo& track)
{
  std::vector<uint8_t> b;
  const size_t sinf = Begin(b, "sinf");
  const size_t frma = Begin(b, "frma");
  b.insert(b.end(), format, format + 4);
  End(b, frma);
  const size_t schm = Begin(b, "schm");
  Put32(b, 0);
  PutType(b, track.cbcs ? "cbcs" : "cenc");
  Put32(b, 0x00010000);
  End(b, schm);
  const size_t schi = Begin(b, "schi");
  const size_t tenc = Begin(b, "tenc");
  Put32(b, track.cbcs ? 0x01000000 : 0);
  b.push_back(0);
  b.push_back(track.cbcs ? Pattern(track) : 0);
  b.push_back(1); // default_isProtected
  b.push_back(track.cbcs ? 0 : IV_SIZE); // default_Per_Sample_IV_Size
  b.insert(b.end(), track.kid.begin(), track.kid.end());
  if (track.cbcs)
  {
    b.push_back(IV_SIZE); // default_constant_IV_size
    b.insert(b.end(), track.iv.begin(), track.iv.end());
  }
  End(b, tenc);
  End(b, schi);
  End(b, sinf);
  return b;
}

// The sample entry gets a sinf box at its end; every box around it grows by as much.
bool ProtectMoov(std::vector<uint8_t>& b, size_t moov, bool video, const CENC::SampleInfo& track)
{
  static const char* const PATH[] = {"trak", "mdia", "minf", "stbl", "stsd"};
  std::vector<size_t> parents{moov};
  size_t box = moov;
  for (const char* type : PATH)
  {
    const size_t end = box + Read32(b, box);
    box = Find(b, box + 8, end, type);
    if (box == end)
      return false;
    parents.push_back(box);
  }
  // stsd: version and flags, entry count, then the entries
  const size_t entry = box + 16;
  if (entry + 8 > box + Read32(b, box))
    return false;
  const std::vector<uint8_t> sinf = Sinf(b.data() + entry + 4, track);
  const size_t entryEnd = entry + Read32(b, entry);
  std::memcpy(b.data() + entry + 4, video ? "encv" : "enca", 4);
  b.insert(b.begin() + static_cast<std::ptrdiff_t>(entryEnd), sinf.begin(), sinf.end());
  parents.push_back(entry);
  for (const size_t parent : parents)
    Write32(b, parent, Read32(b, parent) + static_cast<uint32_t>(sinf.size()));
  return true;
}

// One 'seig' sample group entry per sample of the fragment.
void SampleGroups(std::vector<uint8_t>& b,
                  const std::vector<CENC::SampleInfo>& samples,
                  const CENC::SampleInfo* key)
{
  // The entries of a fragment have one length: its samples are all clear, or all under the
  // scheme of its first encrypted one.
  const bool constantIv = key && key->cbcs;
  const size_t sgpd = Begin(b, "sgpd");
  Put32(b, 0x01000000);
  PutType(b, "seig");
  Put32(b, constantIv ? 21 + IV_SIZE : 20); // length of an entry
  Put32(b, static_cast<uint32_t>(samples.size()));
  for (const CENC::SampleInfo& sample : samples)
  {
    // In a fragment with encrypted samples a clear one counts as protected with nothing
    // encrypted, under the key of the others.
    const CENC::SampleInfo& named = sample.encrypted || !key ? sample : *key;
    b.push_back(0);
    b.push_back(constantIv ? Pattern(named) : 0);
    b.push_back(key ? 1 : 0); // isProtected
    b.push_back(key && !constantIv ? IV_SIZE : 0); // Per_Sample_IV_Size
    b.insert(b.end(), named.kid.begin(), named.kid.end());
    if (constantIv)
    {
      b.push_back(IV_SIZE); // constant_IV_size
      b.insert(b.end(), named.iv.begin(), named.iv.end());
    }
  }
  End(b, sgpd);

  const size_t sbgp = Begin(b, "sbgp");
  Put32(b, 0);
  PutType(b, "seig");
  Put32(b, static_cast<uint32_t>(samples.size()));
  for (uint32_t i = 0; i < samples.size(); ++i)
  {
    Put32(b, 1);
    Put32(b, FRAGMENT_GROUPS + 1 + i);
  }
  End(b, sbgp);
}

// senc, saio and saiz boxes. \p offset is where \p boxes goes, counted from the start of the moof.
void SampleAuxiliaryInfo(std::vector<uint8_t>& boxes,
                         const std::vector<CENC::SampleInfo>& samples,
                         bool withIv,
                         bool withSubsamples,
                         size_t offset)
{
  std::vector<uint8_t> sizes;
  const size_t senc = Begin(boxes, "senc");
  Put32(boxes, withSubsamples ? 0x000002 : 0);
  Put32(boxes, static_cast<uint32_t>(samples.size()));
  const size_t firstInfo = boxes.size();
  for (const CENC::SampleInfo& sample : samples)
  {
    const size_t start = boxes.size();
    if (withIv)
      boxes.insert(boxes.end(), sample.iv.begin(), sample.iv.end());
    if (withSubsamples)
    {
      std::vector<CENC::Subsample> entries;
      if (!sample.encrypted)
        entries.push_back({sample.size, 0});
      else if (sample.subsamples.empty())
        entries.push_back({0, sample.size});
      // The clear size has 16 bits: a longer clear run goes on in entries that encrypt
      // nothing.
      for (CENC::Subsample subsample : sample.subsamples)
      {
        while (subsample.clear > 0xFFFF)
        {
          entries.push_back({0xFFFF, 0});
          subsample.clear -= 0xFFFF;
        }
        entries.push_back(subsample);
      }
      Put16(boxes, static_cast<uint16_t>(entries.size()));
      for (const CENC::Subsample& entry : entries)
      {
        Put16(boxes, static_cast<uint16_t>(entry.clear));
        Put32(boxes, entry.encrypted);
      }
    }
    sizes.push_back(static_cast<uint8_t>(boxes.size() - start));
  }
  End(boxes, senc);

  const size_t saio = Begin(boxes, "saio");
  Put32(boxes, 0);
  Put32(boxes, 1);
  Put32(boxes, static_cast<uint32_t>(offset + firstInfo));
  End(boxes, saio);

  const size_t saiz = Begin(boxes, "saiz");
  Put32(boxes, 0);
  boxes.push_back(0); // no default size
  Put32(boxes, static_cast<uint32_t>(samples.size()));
  boxes.insert(boxes.end(), sizes.begin(), sizes.end());
  End(boxes, saiz);
}

// The traf gets the boxes at its end. The sample data follows the moof, so the data offset of
// the trun, which counts from the start of the moof, grows by as much.
bool ProtectMoof(std::vector<uint8_t>& b,
                 size_t moof,
                 std::vector<CENC::SampleInfo>& queued,
                 const CENC::SampleInfo& track)
{
  const size_t moofEnd = moof + Read32(b, moof);
  const size_t traf = Find(b, moof + 8, moofEnd, "traf");
  if (traf == moofEnd)
    return false;
  const size_t trafEnd = traf + Read32(b, traf);
  const size_t trun = Find(b, traf + 8, trafEnd, "trun");
  if (trun == trafEnd)
    return false;
  const uint32_t trunFlags = Read32(b, trun + 8) & 0xFFFFFF;
  const uint32_t count = Read32(b, trun + 12);
  if (!(trunFlags & 0x000001) || count == 0 || count > queued.size())
    return false;
  const std::vector<CENC::SampleInfo> samples(queued.begin(), queued.begin() + count);
  queued.erase(queued.begin(), queued.begin() + count);

  const CENC::SampleInfo* key = nullptr;
  bool withSubsamples = false;
  bool asTrack = true;
  for (const CENC::SampleInfo& sample : samples)
  {
    if (sample.encrypted && !key)
      key = &sample;
    withSubsamples = withSubsamples || !sample.encrypted || !sample.subsamples.empty();
    asTrack = asTrack && IsDefault(sample, track);
  }

  std::vector<uint8_t> boxes;
  if (!asTrack)
    SampleGroups(boxes, samples, key);
  // 'cbcs' samples without subsamples have nothing stored with them.
  const bool withIv = key && !key->cbcs;
  if (key && (withIv || withSubsamples))
    SampleAuxiliaryInfo(boxes, samples, withIv, withSubsamples, trafEnd - moof);
  if (boxes.empty())
    return true;

  const auto added = static_cast<uint32_t>(boxes.size());
  Write32(b, trun + 16, Read32(b, trun + 16) + added);
  Write32(b, traf, Read32(b, traf) + added);
  Write32(b, moof, Read32(b, moof) + added);
  b.insert(b.begin() + static_cast<std::ptrdiff_t>(trafEnd), boxes.begin(), boxes.end());
  return true;
}
} // namespace

bool CENC::Protect(std::vector<uint8_t>& bytes,
                   std::vector<SampleInfo>& samples,
                   bool video,
                   SampleInfo& track)
{
  size_t pos = 0;
  while (pos + 8 <= bytes.size())
  {
    if (Read32(bytes, pos) < 8 || pos + Read32(bytes, pos) > bytes.size())
      return false;
    if (IsType(bytes, pos, "moov"))
    {
      const auto first = std::find_if(samples.begin(), samples.end(),
                                      [](const SampleInfo& sample) { return sample.encrypted; });
      if (first != samples.end())
        track = *first;
      if (!ProtectMoov(bytes, pos, video, track))
        return false;
    }
    if (IsType(bytes, pos, "moof") && !ProtectMoof(bytes, pos, samples, track))
      return false;
    pos += Read32(bytes, pos);
  }
  return pos == bytes.size();
}
