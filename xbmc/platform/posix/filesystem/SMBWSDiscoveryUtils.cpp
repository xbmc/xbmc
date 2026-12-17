/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SMBWSDiscoveryUtils.h"

#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

#include <arpa/inet.h>

namespace
{
std::vector<std::string_view> SplitOnWhitespace(std::string_view value)
{
  constexpr std::string_view whitespace = " \t\r\n";

  std::vector<std::string_view> tokens;
  size_t start = value.find_first_not_of(whitespace);
  while (start != std::string_view::npos)
  {
    const size_t end = value.find_first_of(whitespace, start);
    tokens.emplace_back(value.substr(start, end == std::string_view::npos ? end : end - start));
    start = value.find_first_not_of(whitespace, end);
  }
  return tokens;
}

bool IsWhitespace(char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsIPv4Address(const std::string& host)
{
  in_addr address;
  return inet_pton(AF_INET, host.c_str(), &address) == 1;
}
} // unnamed namespace

namespace WSDiscovery
{
std::string SelectXAddr(std::string_view xaddrs)
{
  const std::vector<std::string_view> urls = SplitOnWhitespace(xaddrs);
  if (urls.empty())
    return {};

  const auto ipv4 = std::ranges::find_if(urls, [](std::string_view url)
                                         { return IsIPv4Address(GetXAddrHost(url)); });

  return std::string(ipv4 != urls.end() ? *ipv4 : urls.front());
}

std::string GetXAddrHost(std::string_view xaddr)
{
  constexpr std::string_view schemeEnd = "://";

  const size_t found = xaddr.find(schemeEnd);
  if (found == std::string_view::npos)
    return {};

  const std::string_view rest = xaddr.substr(found + schemeEnd.size());
  if (rest.starts_with('['))
    return {};

  return std::string(rest.substr(0, std::min(rest.find(':'), rest.find('/'))));
}

bool IsComputer(std::string_view types, std::string_view computer)
{
  if (!computer.empty())
    return true;

  return std::ranges::any_of(SplitOnWhitespace(types),
                             [](std::string_view type)
                             {
                               const size_t colon = type.rfind(':');
                               const std::string_view name =
                                   colon == std::string_view::npos ? type : type.substr(colon + 1);
                               return name == "Computer";
                             });
}

std::string FindComputer(std::string_view metadata)
{
  // <pub:Computer>NAME/Workgroup:WORKGROUP</pub:Computer>, the sender chooses the prefix.
  // One pass over untrusted input: each tag, then the text after it, is read once.
  constexpr std::string_view computer = "Computer";
  // Comments, CDATA sections and processing instructions, which can hold quotes and '>'
  constexpr std::pair<std::string_view, std::string_view> skipped[] = {
      {"<!--", "-->"}, {"<![CDATA[", "]]>"}, {"<?", "?>"}};

  size_t tagStart = metadata.find('<');
  while (tagStart != std::string_view::npos)
  {
    const auto skip =
        std::ranges::find_if(skipped, [&](const auto& markup)
                             { return metadata.substr(tagStart).starts_with(markup.first); });
    if (skip != std::ranges::end(skipped))
    {
      const size_t skipEnd = metadata.find(skip->second, tagStart + skip->first.size());
      if (skipEnd == std::string_view::npos)
        return {};
      tagStart = metadata.find('<', skipEnd + skip->second.size());
      continue;
    }

    size_t nameEnd = tagStart + 1;
    while (nameEnd < metadata.size() && !IsWhitespace(metadata[nameEnd]) &&
           metadata[nameEnd] != '>' && metadata[nameEnd] != '/' && metadata[nameEnd] != '<')
      ++nameEnd;
    const std::string_view name = metadata.substr(tagStart + 1, nameEnd - tagStart - 1);

    // The end of the tag, skipping quoted attribute values
    size_t tagEnd = nameEnd;
    char quote = 0;
    for (; tagEnd < metadata.size(); ++tagEnd)
    {
      const char c = metadata[tagEnd];
      if (quote)
        quote = (c == quote) ? 0 : quote;
      else if (c == '"' || c == '\'')
        quote = c;
      else if (c == '>')
        break;
    }
    if (tagEnd == metadata.size())
      return {};

    const bool isComputer =
        name.ends_with(computer) &&
        (name.size() == computer.size() || name[name.size() - computer.size() - 1] == ':') &&
        (std::isalpha(static_cast<unsigned char>(name.front())) || name.front() == '_');
    if (!isComputer || metadata[tagEnd - 1] == '/')
    {
      tagStart = metadata.find('<', tagEnd + 1);
      continue;
    }

    // The text up to the next tag, which must end this element
    const size_t textEnd = metadata.find('<', tagEnd + 1);
    if (textEnd == std::string_view::npos)
      return {};

    std::string_view endTag = metadata.substr(textEnd);
    if (endTag.starts_with("</") && endTag.substr(2).starts_with(name))
    {
      endTag.remove_prefix(2 + name.size());
      while (!endTag.empty() && IsWhitespace(endTag.front()))
        endTag.remove_prefix(1);
      if (endTag.starts_with('>'))
        return std::string(metadata.substr(tagEnd + 1, textEnd - tagEnd - 1));
    }
    tagStart = textEnd;
  }
  return {};
}

bool NeedsResolve(std::string_view action)
{
  return action == WSD_ACT_HELLO || action == WSD_ACT_PROBEMATCH;
}

DeviceUpdate AddDevice(
    std::vector<wsd_req_info>& devices,
    wsd_req_info device,
    const std::function<std::optional<std::string>(const wsd_req_info&)>& getComputer)
{
  const auto known = std::ranges::find(devices, device);
  if (known == devices.end())
  {
    const std::optional<std::string> computer = getComputer(device);
    device.computer = computer.value_or("");
    device.metadata_failed = !computer;
    devices.emplace_back(std::move(device));
    return DeviceUpdate::ADDED;
  }

  if (!device.types.empty() &&
      (known->types.empty() ||
       (!IsComputer(known->types, known->computer) && IsComputer(device.types, {}))))
  {
    known->types = std::move(device.types);
    return DeviceUpdate::UPDATED;
  }

  return DeviceUpdate::NONE;
}

bool RemoveDevice(std::vector<wsd_req_info>& devices, std::string_view address)
{
  return std::erase_if(devices, [address](const wsd_req_info& device)
                       { return device.address == address; }) > 0;
}

std::vector<std::string> GetServerHosts(const std::vector<wsd_req_info>& devices)
{
  std::vector<std::string> hosts;
  for (const auto& device : devices)
  {
    // Nothing shows a device without Types is something else if its metadata request failed
    if (!IsComputer(device.types, device.computer) &&
        !(device.types.empty() && device.metadata_failed))
      continue;

    // pub:Computer is "NAME/Workgroup:WORKGROUP" or "NAME/Domain:DOMAIN"
    const size_t slash = device.computer.find('/');
    if (slash != std::string::npos)
      hosts.emplace_back(device.computer.substr(0, slash));
    else if (!device.xaddrs_host.empty())
      hosts.emplace_back(device.xaddrs_host);
  }
  return hosts;
}
} // namespace WSDiscovery
