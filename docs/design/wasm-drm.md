# Browser DRM for WebAssembly

**Status:** Proposed

**Author:** clementperon

**Affected areas:** WebAssembly platform, VideoPlayer (browser pipeline), binary add-on API (`kodi-dev-kit`), inputstream.adaptive

**Related PRs:** [#31759](https://github.com/xbmc/xbmc/pull/31759) (Kodi code, draft), [inputstream.adaptive#2173](https://github.com/xbmc/inputstream.adaptive/pull/2173) (add-on code, draft), [#30942](https://github.com/xbmc/xbmc/pull/30942) (FairPlay on Apple platforms)

**Forum thread:** None yet

## Summary

Kodi for WebAssembly cannot play DRM-protected streams. This proposes to use the DRM that browsers already contain: inputstream.adaptive keeps asking the licence server for the licence, as it does on Android, and the browser decrypts and shows the video. It matters to anyone who watches protected services through add-ons, in a desktop browser or on a Samsung TV. Nothing breaks: only WebAssembly builds change in behaviour, and the add-on API gains one new interface. Still open are the shape of that interface, a small hook in `CVideoPlayer`, and whether inputstream.adaptive accepts a WebAssembly-only decrypter.

*This summary was generated with AI, then reviewed and approved by the author.*

## Why

inputstream.adaptive (ISA) leaves the Widevine CDM library out of its WebAssembly build, because that library cannot run in a browser. Protected streams are therefore refused.

Browsers already contain a DRM system and expose it through [Encrypted Media Extensions](https://www.w3.org/TR/encrypted-media-2/) (EME). Using it helps everyone who watches protected services through add-ons, in a desktop browser or on a Samsung TV.

## What it touches

- **WebAssembly platform:** a new bridge to the browser's key sessions.
- **VideoPlayer:** the browser pipeline and its Media Source Extensions (MSE) backend. `CVideoPlayer` gets one empty virtual function, called from `OpenStream()`; other platforms do not override it.
- **Binary add-on API:** one new interface, for WebAssembly only. Existing instance APIs do not change.
- **inputstream.adaptive:** a new decrypter, built for WebAssembly only.

Kodi would ship no CDM, keys or certificates. With Widevine and PlayReady, neither Kodi nor ISA sees a content key or a decrypted sample.

Maintainers notified: CastagnaIT (inputstream.adaptive), garbear (binary add-on API), reardonia and CrystalP (VideoPlayer). Also keithah, the author of #30942.

## What breaks

Nothing existing. Clear streams play as before, and add-ons keep their `inputstream.adaptive.drm` property. On a Kodi without the interface, the same ISA build still loads, plays clear streams and refuses protected ones.

Limits that will remain:

- Services decide which clients get a licence and at what quality. Some may refuse a browser, or allow only low resolutions.
- Browsers offer EME only on secure pages (HTTPS or localhost).
- On the desktop, licence servers and CDNs must allow cross-origin requests (CORS).
- Kodi's scalers, shaders and video screenshots do not apply. This is already so for everything the browser pipeline plays.
- On Samsung TVs, protected H.264 High 10 does not play. The browser's MSE pipeline cannot decode it there; clear streams use the Tizen WASM Player instead.
- Protected audio plays only in formats the browser supports. Kodi converts other formats for clear streams, but has to decode them first.

## Open questions

For Kodi:

1. Is a platform interface obtained with `GetInterface()` the right place for this?
2. Is the hook in `CVideoPlayer::OpenStream()` acceptable, or should an add-on be able to say earlier that a stream is encrypted?
3. The MSE backend needs the encryption scheme and default key ID before the first encrypted sample. The prototype puts them in the session ID, as `eme_<session>:<cenc|cbcs>:<key ID>`. Is that acceptable, or should the interface or `STREAM_CRYPTO_SESSION` carry them?

For inputstream.adaptive:

4. Is a WebAssembly-only decrypter acceptable in the add-on, and is `SECURE_PATH` the right way to describe it?
5. How should it report HDCP limits, when the browser only gives a status for each key? The draft reports a refused key with `HDCP_RESTRICTED`. Playback then stops with a message, or, with `check_hdcp` set to `license`, only the streams with that key are left out.

## Proposal

The first version covers Widevine and PlayReady, `cenc` and `cbcs`, in desktop browsers that offer them and on Samsung TVs.

| | Who asks for the licence | Who decrypts |
| --- | --- | --- |
| Android | ISA, through `MediaDrm` | `MediaCodec` |
| WebAssembly (proposed) | ISA, through EME | the browser |
| Apple (#30942, draft) | Kodi | the system's `AVPlayer` |

```
ISA                          Kodi                          Browser
manifest, init data    -->   WASM_EME: create_session -->  key session
licence server  <--------    read_message             <--  licence request
licence         -------->    update                   -->  keys usable
encrypted samples +    -->   VideoPlayer, then the
crypto info                  MSE backend: fragmented  -->  <video> decrypts,
                             MP4 with encryption boxes     decodes and shows
```

**The interface.** On Android, ISA calls `MediaDrm` itself through JNI. An add-on on WebAssembly has no such route to the browser, so Kodi provides one. `WASM_EME` has its own version and is obtained like `kodi/platform/android/System.h`:

```c
struct AddonToKodiFuncTable_wasm_eme
{
  int (*probe_key_system)(const char* key_system);
  void (*set_server_certificate)(const char* key_system, const uint8_t* certificate, size_t size);
  int (*create_session)(const char* key_system, const char* init_data_type,
                        const uint8_t* init_data, size_t size);
  ssize_t (*read_message)(int session, uint8_t* buffer, size_t capacity);
  int (*update)(int session, const uint8_t* response, size_t size);
  enum WASM_EME_KEY_STATUS (*key_status)(int session, const uint8_t* key_id);
  void (*close_session)(int session);
};
```

`WASM_EME_KEY_STATUS` has the values of [`MediaKeyStatus`](https://www.w3.org/TR/encrypted-media-2/#dom-mediakeystatus), plus three for a failed session, a session without keys yet and a key it does not have.

**The player.**

- The MSE backend passes the encrypted samples to the `<video>` element. FFmpeg's MP4 muxer cannot pass them through, so Kodi adds the encryption boxes to its output.
- Encrypted streams always use this backend, because WebCodecs cannot decrypt. This includes Samsung TVs: with the Tizen WASM Player's own DRM the TV contacts the licence server itself, so ISA could not apply an add-on's headers and wrappers.
- An add-on reports that a stream is encrypted only when it is opened, which is after the players were chosen. The hook in `OpenStream()` lets the WebAssembly player choose again.

**inputstream.adaptive.** A decrypter in `src/decrypters/eme/` reports `SECURE_PATH`, like `widevineandroid`.

**Not included.** FairPlay: the add-on API has no key system value for it, and #30942 is discussing its naming and properties. It can be added later. Clear Key: ISA already decrypts it in software.

## Options and trade-offs

| | Why not |
| --- | --- |
| Kodi asks for the licence | Repeats ISA's request, wrapper and property code in core |
| The page's JavaScript plays the manifest with an existing web player | Bypasses ISA and VideoPlayer, and needs a second player core |
| Hand the stream to the system, as #30942 does | On Apple platforms, Apple's API for feeding FairPlay samples failed without a private entitlement in the test described in #30942. Browsers accept samples from the page |
| The TV's own DRM through the Tizen WASM Player | Samsung only, and the TV contacts the licence server itself. Not using it gives up protected H.264 High 10 on these TVs. Using it with the browser's keys is [unproven](#tizen-wasm-player-with-the-browsers-keys) |
| Plain exported functions instead of an interface | Tried first. It creates a dependency outside the add-on API, with no version |

## Tizen WASM Player with the browser's keys

This is not part of the proposal. It would allow protected H.264 High 10 on Samsung TVs, but it has not worked so far.

The Player's JavaScript API accepts encrypted packets, with the same information as Kodi's `DEMUX_CRYPTO_INFO`:

| `DEMUX_CRYPTO_INFO` | Packet field |
| --- | --- |
| `clearBytes`, `cipherBytes` | `subsamples`, each with `clearBytes` and `encryptedBytes` |
| `iv`, `kid` | `initializationVector` (16 bytes), `keyId` |
| `mode` | `encryptionMode` (`cenc` or `cbcs`) |
| `cryptBlocks`, `skipBlocks` | `cryptByteBlock`, `skipByteBlock` |

Results on an S95F (Tizen 9), with usable Widevine keys and a 480p H.264 `cenc` stream:

- `ElementaryMediaTrack.setMediaKeySession()` throws `NotSupportedError`. It does so for PlayReady sessions too.
- With `setMediaKeys()` on the `<video>` element only, the Player starts, but it does not decrypt the packets. An encrypted stream gives a corrupted picture, while clear video declared as encrypted looks right, which it would not if it were decrypted. ClearKey gives the same results. Without keys, the Player fires `waitingforkey` and waits. The same encrypted stream plays correctly through MSE and EME.
- An 8-byte `initializationVector` in an encrypted packet closes the app. Padding it to 16 bytes with zeros avoids this.

So the Player cannot play protected streams on this TV, and an application has no known way around it. If Samsung adds support, the interface and the add-on would not change. Kodi would offer the Player for encrypted streams, fill in the fields above, and attach the keys to the Player's `<video>` element. Changing NAL length prefixes to start codes must keep the subsample sizes correct.

## Could it be isolated?

Mostly. Licences stay in the add-on, and the Kodi side is built for WebAssembly only, except for the hook in `CVideoPlayer`. The part in core cannot move to an add-on, because only Kodi can reach the page and its `<video>` element.

## Merge plan

1. [#31531](https://github.com/xbmc/xbmc/pull/31531), which changes the same player code. It does not depend on this design.
2. [#31759](https://github.com/xbmc/xbmc/pull/31759): the interface and the player changes in Kodi.
3. [inputstream.adaptive#2173](https://github.com/xbmc/inputstream.adaptive/pull/2173): the decrypter, once the interface is merged.

Still missing in the drafts:

- **Security level.** They request no robustness level from the browser.
- **PlayReady custom data.** The `custom_data` property is not supported.
- **TV run.** The current code has only run in Chrome on macOS.

## Proof of concept (optional)

The two draft PRs contain the code.

Tested with public test streams (Axinom and Shaka), H.264 with AAC. Playback and seeking worked in each case.

| | Widevine `cenc` | Widevine `cbcs` | PlayReady `cenc` | PlayReady `cbcs` |
| --- | --- | --- | --- | --- |
| Chrome on macOS | yes | yes | not offered | not offered |
| Samsung S95F (Tizen 9) | yes \* | yes \* | yes \* | yes \* |

\* With an earlier version of the prototype. Not repeated since.

In Chrome, the quality of a protected stream also changes without a break: with Widevine (one key), and in the prototype with the browser's Clear Key and a different key for each quality.

Not tested: real services, HEVC, 4K, other browsers, other TVs, and quality changes on the TV. A clear 4K 10-bit HEVC clip did play through MSE on the S95F.

Also tested in Chrome with the drafts: licence renewal, keys refused for the security level, keys refused for HDCP (simulated), and the PlayReady licence wrappers (with a simulated PlayReady, because Chrome on macOS has none).

## History

- 2026-12-27: Initial proposal.
- 2026-12-28: Linked the draft PRs.
- 2027-01-01: Added the test results of the Tizen WASM Player with the browser's keys.
