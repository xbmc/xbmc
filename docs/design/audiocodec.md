# Audio codecs as add-ons in VideoPlayer

**Status:** Proposed

**Author:** keithah

**Affected areas:** VideoPlayer audio codecs, PAPlayer music playback (`VideoPlayerCodec`), binary add-on ABI (`kodi-dev-kit`), add-on manager/registry, inputstream add-ons

**Related PRs:** Design process [#31203](https://github.com/xbmc/xbmc/pull/31203)

**Forum thread:** None yet

## Summary

I'd like to have the ability to use audio codecs as add-ons in VideoPlayer, similar to what we do in PAPlayer today. PAPlayer supports installable binary audio decoder add-ons (`kodi.audiodecoder`, e.g. `audiodecoder.snesapu`); VideoPlayer's audio codecs are compile-time only — Android MediaCodec, an internal passthrough reframer, and FFmpeg — with no add-on path at all. This proposes a new packet-based `kodi.audiocodec` instance type for VideoPlayer, modelled on the existing `kodi.videocodec`, selected by demuxed codec and adapted into the existing `CDVDAudioCodec` interface. Nothing breaks: with no matching add-on installed, selection is byte-for-byte today's HW → passthrough → FFmpeg chain, and the PAPlayer ABI is untouched. One wrinkle reviewers should note: PAPlayer's built-in fallback (`VideoPlayerCodec`) calls the same codec factory, so a standalone branch there would also serve — and could capture — ordinary music playback unless scoped to VideoPlayer only. The open questions are the new instance type vs extending the PAPlayer ABI, that scoping, factory precedence (an add-on codec would pre-empt MediaCodec and passthrough for that codec), and matching by FFmpeg codec name string vs a videocodec-style enum.

## Why

PAPlayer users can install codec add-ons for formats FFmpeg handles poorly or not at all (chiptune/game-audio decoders like SNESAPU are the canonical example; the same add-ons are used for library tagging and multi-track files). The moment the same audio lives in a video container — or comes from a PVR/inputstream source — that choice disappears: only the built-in decoders exist.

VideoPlayer already solved the analogous problem for video: `kodi.videocodec` add-ons decode packets inside VideoPlayer, routed per-stream through the inputstream add-on that owns the stream. Audio has no equivalent — a gap, not a design decision anyone recorded.

Who benefits: users who need non-FFmpeg audio decoding in video playback; inputstream add-on authors who need to decrypt+decode their own audio (the video sub-instance pattern exists precisely for this); and add-on authors who currently maintain two unrelated mental models (`audiodecoder` pull-PCM for music, nothing for video).

## What it touches

- **VideoPlayer:** `CDVDFactoryCodec::CreateAudioCodec` gains two branches (inputstream sub-instance, standalone registry) ahead of the existing HW registry; new `CAddonAudioCodec` adapter implementing `CDVDAudioCodec`. `CVideoPlayerAudio`, AudioEngine, and the `CDVDAudioCodec` interface itself are unchanged.
- **PAPlayer:** its built-in fallback codec, `VideoPlayerCodec`, obtains its decoder from the same `CreateAudioCodec` factory (`VideoPlayerCodec.cpp:151`, passthrough allowed, as for music streams carrying AC3/DTS). New factory branches therefore also affect music playback — most music (mp3/aac/flac/ogg/…) decodes through `VideoPlayerCodec` when no `audiodecoder` add-on claims the extension, and items routed to PAPlayer via an inputstream add-on (`inputstream-player=audiodefaultplayer`) reach the sub-instance branch too. Whether the branches serve PAPlayer, or are limited to VideoPlayer callers, is open question 7.
- **Add-on ABI:** new instance type `ADDON_INSTANCE_AUDIOCODEC` (next free id 114) with C and C++ dev-kit headers; version registration in `versions.h`; new depends stub `kodi.binary.instance.audiocodec`.
- **Add-on manager:** new `AddonType::AUDIOCODEC` + `kodi.audiocodec` extension point; `CExtsMimeSupportList` gains a codec-name registry beside its extension/mimetype maps.
- **Inputstream:** `IAddonProvider::InstanceType` gains `AUDIOCODEC`; `CInputStreamProvider` answers it like `VIDEOCODEC`. The `externalInterfaces` plumbing already carries the owning add-on on every decode-capable stream — no demux changes.

VideoPlayer/PVR, PAPlayer/music-playback, add-on ABI, and inputstream maintainers have yet to be notified; that notification is part of the agreement process for this doc.

## What breaks

- **Nothing existing.** No matching add-on → identical selection and behaviour. The PAPlayer `audiodecoder` ABI (v4.0.0), its add-ons, tagging, and `*_adecstrm` tracks are untouched. No skin, settings, or user-data changes in v1.
- **Behaviour change (opt-in via installing an add-on):** a standalone add-on claiming a codec pre-empts MediaCodec and passthrough for that codec. Disabling the add-on restores today's behaviour; the supported-codecs GUI list is a follow-up.
- **Music playback (if the branches are unscoped):** because `VideoPlayerCodec` uses the same factory, an installed `audiocodec` add-on would also take over PAPlayer decoding for the codecs it claims — e.g. an `aac` add-on would decode music AAC files that today go to FFmpeg, and an `ac3`/`dts` add-on would stop music passthrough there too; likewise an inputstream add-on's audio sub-instance would decode its `audiodefaultplayer` music items. Scoping the branches to VideoPlayer callers only (open question 7) avoids this entirely.
- **New ABI surface to maintain:** instance 114, dev-kit headers, and the registry become permanent API. Evolution is append-only (function tables zero-initialised, new entries at the end) — the rule existing instance types already rely on.
- **Add-on authors:** existing `audiodecoder.*` add-ons do *not* work in VideoPlayer — the PAPlayer ABI is file-pull PCM with no packets or timestamps, so a port to the packet ABI is required. This must be documented clearly so nobody assumes otherwise.

## Open questions

1. New instance type `kodi.audiocodec` (proposed) vs appending packet functions to the PAPlayer `audiodecoder` ABI and bumping it to 4.1.0?
2. Factory precedence: external instance → standalone add-on → HW → passthrough → FFmpeg (proposed), accepting that a matching add-on pre-empts passthrough/MediaCodec — or should HW/passthrough stay first?
3. Match standalone add-ons by FFmpeg descriptor codec **name string** (`aac`, `opus`, …; proposed) or by a `VIDEOCODEC_TYPE`-style enum?
4. Should a failed inputstream audio sub-instance fall through to the built-in chain (proposed), unlike video's exclusive failure? An inputstream may ship videocodec only.
5. Frame buffers owned by the add-on until the next `GetData` (proposed), or do we want Kodi-allocated buffers like videocodec's `get_frame_buffer`?
6. Include inputstream sub-instance routing in the first landing (proposed: yes, it's small once the adapter exists)?
7. Should the add-on branches also serve PAPlayer music playback, or be limited to VideoPlayer callers — e.g. via a `CreateAudioCodec` parameter that `CVideoPlayerAudio` sets and `VideoPlayerCodec` does not? Does that parameter gate both branches (standalone registry *and* inputstream sub-instance — PAPlayer reaches the latter for `inputstream-player=audiodefaultplayer` items), or only the standalone one? Unscoped is simpler and arguably consistent (one codec choice everywhere), but it changes music decoding/passthrough for anyone with a matching add-on installed, and it obliges the adapter to implement both the packet-retain/retry backpressure queue and the weaker threading contract described in the Proposal (PAPlayer's `VideoPlayerCodec` frees packets after `AddData`, unlike VideoPlayer, and calls the codec from a job thread during `Init` as well as from the PAPlayer thread thereafter) — the sub-instance branch needs both too if PAPlayer is in scope.

## Proposal

A new packet-based binary add-on instance type, `kodi.audiocodec`, for VideoPlayer audio — the audio mirror of `kodi.videocodec`. Deliberately *not* a reuse of PAPlayer's `kodi.audiodecoder`: that ABI pulls PCM from a file path (`Init(file)`, `ReadPCM`, ms `Seek`), while VideoPlayer feeds demuxed packets with µs timestamps (`DemuxPacket → CDVDAudioCodec::AddData/GetData → DVDAudioFrame`) from sources that often have no file at all (live TV, inputstreams). One instance type carrying both consumption models would compromise both.

The add-on ABI is five functions — `open(initdata)`, `add_data(packet)`, `get_data(frame)`, `reset()`, `get_name()` — with a return enum mirroring videocodec's (`NONE/ERROR/BUFFER/FRAME/EOF`). `add_data` returns false meaning "not consumed, will be retried" — the existing `CDVDAudioCodec::AddData` backpressure contract, which VideoPlayer honours by re-queueing the packet. PAPlayer's `VideoPlayerCodec` does not: it frees each packet after `AddData` and treats the bool result as success (a false converts to 0, never reaching its `ret < 0` error path, `VideoPlayerCodec.cpp:384-391`). So if the branches serve PAPlayer (open question 7), the adapter must own the retry: copy and retain a packet whose `add_data` returned false, and re-offer it on the next `ReadPCM`/`AddData` cycle until consumed — the packet must never be silently dropped. If the branches are scoped to VideoPlayer only, no such queue is needed; either way, false keeps its "not consumed" meaning and is never forwarded-and-forgotten. Init data carries demuxer hints with no FFmpeg types: codec name string, audio profile, samplerate/channels/bitrate hints, channel layout as `AudioEngineChannel[]`, extradata, codec tag, and crypto session. Frames declare format/layout/samplerate/profile directly in the shipped `AudioEngineDataFormat`/`AudioEngineChannel` enums (planar allowed, RAW/bitstream output is not — passthrough stays the internal reframer's job); duration is computed by Kodi from frame count and samplerate, as the FFmpeg codec already does. Frame buffers are add-on-owned and valid until the next `get_data`, matching the existing `DVDAudioFrame` contract.

On the Kodi side, a `CAddonAudioCodec` adapter (`CDVDAudioCodec` + `IAddonInstanceHandler`, modelled on `CAddonVideoCodec`) validates every frame (format, samplerate, layout, plane count) before it can reach AudioEngine. Selection happens in `CDVDFactoryCodec::CreateAudioCodec`: inputstream sub-instance first (via the existing `externalInterfaces`/`IAddonProvider` route), then standalone add-ons whose `addon.xml` declares the stream's codec name (new codec-name map in `CExtsMimeSupportList`, refreshed on add-on enable/disable like the existing maps), then today's HW → passthrough → FFmpeg chain. Because PAPlayer's `VideoPlayerCodec` calls the same factory, both add-on branches would serve music playback as well unless scoped to VideoPlayer callers — that scoping is open question 7. PAPlayer does reach the sub-instance branch: items carrying the `inputstream` and `inputstream-player=audiodefaultplayer` properties are routed to PAPlayer, where `VideoPlayerCodec` opens them through the inputstream add-on and `CDVDDemuxClient` copies `externalInterfaces` into the stream hint (`DVDDemuxClient.cpp:627`), whenever the add-on marks the stream decodable. Any add-on create/open failure falls through to the next candidate; a broken codec degrades to FFmpeg — with one limit: for an *encrypted* inputstream stream whose add-on codec fails to open, FFmpeg rejects the hint too (it refuses `cryptoSession` hints, `DVDAudioCodecFFmpeg.cpp:41-47`), so without a suitable hardware decoder fall-through still ends in a dead stream. That is today's behaviour for such streams; the proposal does not promise recovery there, only that it adds no new failure mode. Standalone add-ons are parentless instances; sub-instances are parented to the owning inputstream instance, videocodec-style. Multiple instances are supported. Threading differs by caller and the ABI must say so honestly: in VideoPlayer all codec calls after open run on the `CVideoPlayerAudio` thread, as with every existing codec. In PAPlayer they do not — `VideoPlayerCodec::Init` runs on a `CJobManager` job thread (PAPlayer submits queueing there, `PAPlayer.cpp:219`) and already calls `AddData`/`GetData` while probing up to ten packets for format discovery (`VideoPlayerCodec.cpp:180-189`), while steady-state `ReadPCM`/`Seek` run on the PAPlayer thread (`PAPlayer.cpp:784,789`). So if the branches serve PAPlayer, the contract is "calls are sequential but may move between threads" — never concurrent on one instance, but add-ons must not assume thread affinity. (The adapter could alternatively pin affinity by marshalling, but that is new machinery PAPlayer codecs have never needed; stating the weaker contract is the honest default, and is a further cost of the unscoped option in question 7.)

Exact ABI signatures, the frame-validation rules, and the file-by-file touch list belong to the implementation series (§Merge plan), once direction is agreed here.

## Options and trade-offs

- **New `kodi.audiocodec` instance type (proposed).** Mirrors `kodi.videocodec` exactly; PAPlayer's ABI and installed base untouched; each player gets the consumption model it actually has. Cost: a second audio-decoder ABI to maintain, and `audiodecoder.*` add-ons need a port.
- **Extend `audiodecoder` append-only (bump to 4.1.0).** One audio-decoder instance type; add-ons could offer both file-pull and packet modes. Cost: PAPlayer must capability-gate everywhere the new functions are absent; the two models (pull PCM vs push packets) differ enough that "one ABI" is mostly nominal; and existing add-ons silently lack VideoPlayer support — easy to misread as a bug.
- **Bridge `ICodec` into VideoPlayer over `ReadPCM`.** Reuse PAPlayer add-ons as-is by treating their output as a PCM stream inside a `CDVDAudioCodec`. Cost: needs a file (live/inputstream sources have none) or double-demuxing, has no timestamps (synthesised PTS only → A/V sync suffers), and ms-seek vs demuxer-seek mismatch. Rejected.
- **Do nothing.** VideoPlayer audio stays compile-time only. Cost: the PAPlayer/VideoPlayer codec gap persists, and inputstream add-ons needing custom audio decode remain blocked (or reimplement inside the inputstream, duplicating the player).

## Could it be isolated?

The *decoders* stay add-ons — that's the point. But the selection point cannot be isolated: only `CDVDFactoryCodec` sees the demuxed stream hint (codec, extradata, crypto, owning inputstream) at the right time, and only `CDVDAudioCodec` is the interface VideoPlayer's sync/buffering machinery already trusts. So the core change is necessarily a factory branch plus one adapter class; everything else (registration, registry, provider enum) is mechanical plumbing. No settings, skins, or GUI changes in v1. Note the factory is shared with PAPlayer's `VideoPlayerCodec`: scoping the new branches to VideoPlayer callers (open question 7) is an explicit parameter there, not a side effect to ignore.

## Merge plan

1. **This design PR** — agreement on direction only (new instance type, packet ABI shape, factory precedence, name-string matching). No code.
2. **Registration PR(s):** instance id + versions, `AddonType`/extension point, depends stub, dev-kit C/C++ headers, codec registry in `CExtsMimeSupportList`. No behaviour change.
3. **Adapter PR:** `CAddonAudioCodec` + factory branches + provider enum. Lands dark (no add-ons exist yet).
4. **Reference add-on** (external binary-addons repo): port a real decoder (e.g. AAC or Opus via an existing library) to prove the ABI end-to-end — sync, seek, track switch, late samplerate. Acceptance is manual-matrix against the FFmpeg codec; there are no codec-addon tests in-tree today.
5. **Follow-ups (own PRs/docs):** supported-codecs GUI list; passthrough-capable add-on codecs; unknown-codec (FourCC-only) matching — the one case where this beats PAPlayer in power, since FFmpeg-name matching bounds v1.

Each series step builds and passes existing tests with no add-on installed; behaviour with no matching add-on is unchanged throughout.

## Proof of concept (optional)

None yet — no ABI code has been written, deliberately: this doc comes first, per [#31203](https://github.com/xbmc/xbmc/pull/31203). The design is grounded in two working in-tree precedents (`kodi.videocodec` packet routing; `kodi.audiodecoder` registration/registry lifecycle) rather than a new prototype. Step 4 above is the planned proof; reviewers who want evidence before agreement can ask for the adapter + reference add-on as a `Don't merge` draft PR on a fork branch.

## History

- 2026-12-14 — Initial proposal.
- 2026-12-14 — Review feedback: PAPlayer's `VideoPlayerCodec` calls the same `CreateAudioCodec` factory, so an unscoped standalone branch would also capture music playback. Affected areas, impact sections and open questions updated (new question 7 on scoping).
- 2026-12-14 — Review feedback: PAPlayer also reaches the inputstream sub-instance branch (`inputstream-player=audiodefaultplayer` via `CDVDDemuxClient`); question 7 widened to cover both branches. Encrypted-stream fallback limit and PAPlayer `add_data` backpressure (retain/retry in the adapter) now stated in the Proposal.
- 2026-12-14 — Review feedback: threading contract corrected — PAPlayer opens/probes the codec on a job thread and reads on the player thread, so "confined to the audio thread" holds only for VideoPlayer; PAPlayer scope now carries the weaker sequential-but-thread-hopping contract.
