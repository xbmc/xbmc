# HOW-TO: Play FairPlay Streaming from an add-on

On macOS, iOS and tvOS, Kodi plays HLS streams protected with FairPlay Streaming through the system's `AVPlayer`. This document is for video add-on authors. It describes what an add-on sets on the `ListItem`, and what differs from a Widevine item played by inputstream.adaptive.

## Table of Contents
1. **[Check for support](#1-check-for-support)**
2. **[The item](#2-the-item)**
3. **[License options](#3-license-options)**
4. **[Placeholders](#4-placeholders)**
5. **[Subtitles](#5-subtitles)**
6. **[Limits](#6-limits)**

## 1. Check for support
Ask Kodi, do not test the platform:

```python
if xbmc.getCondVisibility('System.HasFairPlay'):
    # request the HLS/FairPlay stream of the service
else:
    # request the DASH/Widevine stream
```

A Kodi that does not know the condition answers false.

## 2. The item
The path is the HLS playlist. The license is described in the `avplayer.drm` property, with the same JSON layout inputstream.adaptive uses for other key systems. The key system is `com.apple.fps`; `com.apple.fairplay` is accepted too.

```python
li = xbmcgui.ListItem(path=hls_playlist_url)
li.setProperty('avplayer.drm', json.dumps({
    'com.apple.fps': {'license': {
        'server_url': license_url,
        'server_certificate_url': certificate_url,
        'req_headers': 'Authorization=Bearer%20abc',
    }}}))
xbmcplugin.setResolvedUrl(handle, True, li)
```

Kodi plays an item that has such an entry itself. inputstream.adaptive does not have to be installed, and the `inputstream` property is not needed.

Headers for the playlist and the segments are read from `avplayer.manifest_headers` and `avplayer.stream_headers`, written as `name=value&name2=value2` with URL encoded values. AVPlayer receives one combined set for all media requests. Stream headers win on duplicate names. Only supply headers suitable for every playlist and segment host.

All requests are made with a Safari user agent, because FairPlay streams are made for Safari and some services refuse other clients. A `User-Agent` in `req_headers` replaces it for the license request.

## 3. License options
Entries of `license`. `server_url` and one of the two certificate entries are required.

| Entry | Meaning |
| --- | --- |
| `server_url` | License server. May contain placeholders |
| `server_certificate` | FairPlay application certificate of the service, DER, base64 encoded |
| `server_certificate_url` | Where to download the certificate, used when `server_certificate` is not set |
| `req_headers` | Headers of the license request, `name=value&name2=value2` with URL encoded values |
| `req_data` | Body of the license request, base64 encoded, may contain placeholders. Without it the body is the key request as the system made it |
| `wrapper` | Encodings applied to the body, in order, comma separated: `base64`, `urlenc` |
| `unwrapper` | Decodings applied to the response, in order, comma separated: `json`, `base64` |
| `unwrapper_params` | For `json`: `{"path_data": "result/keys/0/ckc"}`, the path of the license in the response |
| `content_id` | Content identifier given to the system for the key request. May contain key URI placeholders. Without it, the key URI of the playlist without `skd://` |

A license request that is not answered within 15 seconds fails.

## 4. Placeholders
For the key URI of the playlist (`skd://...`), in `content_id`, `server_url` and `req_data`:

| Placeholder | Replaced by |
| --- | --- |
| `{SKD}` | The key URI |
| `{SKD-U}` | The key URI, URL encoded |
| `{SKD-ID}` | The key URI without its scheme |
| `{SKD-HOST}` | The host of the key URI |
| `{SKD-PARAM:name}` | The value of the query parameter `name` of the key URI |

For the license request, in `server_url` and `req_data`:

| Placeholder | Replaced by |
| --- | --- |
| `{CHA-RAW}` | The key request (SPC) |
| `{CHA-B64}` | The key request, base64 encoded |
| `{CHA-B64U}` | The key request, base64 and then URL encoded |
| `{CONTENT-ID}` | The content identifier |

## 5. Subtitles
Kodi draws the subtitles, with the user's subtitle settings. Both subtitle renditions of the HLS playlist and files given with `ListItem.setSubtitles()` can be selected.

## 6. Limits
* HLS only. The service has to offer the content with FairPlay (`cbcs` or SAMPLE-AES) and a FairPlay license server.
* The system decodes and renders. Kodi's video and audio settings that act on decoded pictures or sound do not apply.
* The system hides protected video in screen captures, while the screen is shared, and on displays without output protection.
