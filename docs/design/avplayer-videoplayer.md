# FairPlay HLS playback in VideoPlayer on Apple platforms

**Status:** Proposed

**Author:** keithah

**Affected areas:** VideoPlayer, Darwin, player selection, add-ons

**Related PRs:** [#31833 (Option A)](https://github.com/xbmc/xbmc/pull/31833), [#30942 (separate core)](https://github.com/xbmc/xbmc/pull/30942)

**Forum thread:** None yet

## Summary

This is a proposal to extend VideoPlayer with a generic platform-managed
playback backend that delegates the entire media pipeline while retaining
shared Kodi player infrastructure.

While this covers AVPlayer, it could be extended to other platforms as well.
It builds on the work done for webOS and WebAssembly, but those integrations
take over after demuxing and FairPlay needs an earlier handoff.

## Why

Kodi users on macOS, iOS and tvOS need a way to play FairPlay-protected
HLS from add-ons. [The prototype](https://github.com/xbmc/xbmc/pull/30942)
registers AVPlayer as a separate player core. [Review feedback](https://github.com/xbmc/xbmc/pull/30942#issuecomment-8159351033)
asks whether VideoPlayer could handle it the way it handles Android MediaCodec.

The difference is who supplies the encrypted samples. On Android, Kodi can
send individual packets to MediaCodec even when video goes straight to a
surface. The prototype reports that attaching a FairPlay key to app-supplied
samples failed without a private entitlement. The working path gives AVPlayer
the HLS URL. Apple then controls track loading, demuxing, decoding and timing.

## What it touches

VideoPlayer needs to choose a playback path before opening an input stream.
The webOS and WebAssembly implementations choose their playback pipelines
after Kodi opens the demuxer. That point comes too late for FairPlay.

Darwin owns the AVFoundation objects, license exchange and protected video
layer. Kodi draws the OSD and subtitles above that layer. Both options need
review from VideoPlayer and Darwin maintainers, plus feedback from add-on
authors on the item properties.

## What breaks

Both options keep the existing VideoPlayer name. Neither adds a player
to the selection menu. No binary add-on ABI, skin or database changes
are planned. Existing unprotected
items keep their current playback path. Add-ons opting in supply a FairPlay
HLS URL and license configuration. We propose keeping the prototype's
`avplayer.drm`, `avplayer.manifest_headers` and `avplayer.stream_headers`
properties.

Protected video cannot be captured through Kodi's renderer. Kodi should
hide unavailable decoder statistics and disable unsupported controls.
A rejected license must produce one playback error and leave the next
item playable. Kodi must avoid retrying the protected URL as clear media.

## Open questions

1. Should Darwin own the FairPlay playback loop (A), or should VideoPlayer
   own the lifecycle for both playback paths (B)?
2. Should a FairPlay item always select VideoPlayer, or should an explicit
   player selection or custom player rule take precedence?
3. Should the first release cover on-demand HLS only, or also require live
   playback with a moving seek window?

## Proposal

Prefer **B**. Keep one VideoPlayer instance and select the playback path
for each item, including items opened while another file is playing.

1. Inspect the resolved item before Kodi probes the URL or opens an input
   stream. Use the normal path unless the item requests FairPlay on Darwin.
2. Let AVPlayer open the asset and handle key requests. Send readiness,
   time, seek completion, track changes, failure and end events back to
   the VideoPlayer thread. Wait for commands or events while Apple plays.
3. Use Apple's playback position and seekable range for Kodi's time display,
   seek controls and bookmarks. Publish tracks through VideoPlayer's existing
   stream lists. VideoPlayer sends the application callbacks once per item.
4. On stop or replacement, save the outgoing position, invalidate its event
   handlers and detach its observers and video layer. Ignore late events
   tagged with the old item ID. Avoid synchronous calls to Apple's main
   thread while that thread could be waiting for VideoPlayer to stop.

The shared loop must continue servicing synchronization messages. The
existing close and replacement paths both call `UpdateClosingItem()`,
which dereferences `m_pInputStream`. Separate disc-specific cleanup from
shared bookmark handling so an Apple session can close without an input
stream.

## Options and trade-offs

### A. Darwin subclass with its own FairPlay loop

Register `CAVPlayerDarwin` under the existing VideoPlayer name, as Kodi
does for webOS and WebAssembly. Delegate ordinary files to the base class.
For FairPlay, open the asset directly in AVPlayer and handle controls,
state queries and teardown in the subclass. The prototype adds
`IPlayer::CanOpenInPlace()` so the application can close and reopen playback
when crossing between paths.

This keeps most changes on Darwin and reuses more of the prototype.
Darwin must keep callback ordering, resume, track selection and error
handling consistent with the base class as VideoPlayer evolves.

### B. Optional playback backend inside VideoPlayer

Keep the worker thread, message queue, settings, bookmarks and application
callbacks in VideoPlayer. Let Darwin provide a per-item object that accepts
playback commands and reports events and stream information. A Darwin
subclass could supply the object through a single factory hook.

This shares lifecycle behavior across both paths. It requires changes to
common code, especially item replacement and command handling. Keep the
interface limited to operations needed by AVPlayer. If it grows to mirror
`IPlayer`, reconsider A before expanding it further.

## Could it be isolated?

An add-on can provide the URL and license configuration. The tested
AVPlayer path also needs access to Kodi's native window and playback
lifecycle. Keep Objective-C++ and FairPlay handling in Darwin. Leave
inputstream.adaptive and the existing packet-based pipelines unchanged.

## Merge plan

1. Prove the selected approach with a regular file, a FairPlay item and
   another regular file in one playlist. Verify resume and callback order.
2. For B, test the shared lifecycle with a fake backend before enabling
   Darwin playback. For A, test the reopen decision and Darwin overrides.
3. Integrate the Apple controller, key session, layer and subtitles from
   the prototype. Test all four regular/FairPlay transitions, rapid skips,
   stop during license acquisition, failed licenses, seeking, track changes
   and natural end on macOS, iOS and tvOS. Check ordinary playback on a
   non-Apple build. Document the add-on contract with the feature.

## Proof of concept (optional)

[#31833](https://github.com/xbmc/xbmc/pull/31833) implements Option A as a
standalone draft against master. It bypasses VideoPlayer's usual bookmark
saving for FairPlay. Apple builds and device playback still need verification.

[#30942](https://github.com/xbmc/xbmc/pull/30942) demonstrates the separate
core approach. Option B remains a proposal.

## History

- 2026-12-31 — Initial draft for discussion. No architecture selected.
