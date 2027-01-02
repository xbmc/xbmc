# Playing a section of a source

**Status:** Proposed
<!-- Proposed | Agreed | In progress | Done | Parked | Not pursued | Superseded -->

**Author:** da-anda
**Affected areas:** players (`IPlayer`, PAPlayer, VideoPlayer), `CFileItem`, music library (CUE sheets, audiobooks), playlists (M3U)
**Related PRs:** None
**Forum thread:** None

## Summary

Some items play only a section of a file: a CUE track, an audiobook chapter, a Blu-ray playlist, an episode in a file that holds several. Today each of these reaches the player in its own way, mostly through start and end offsets on `CFileItem` that also mean "resume" or a stack position. For video files holding multiple episodes, VideoPlayer uses EDL cuts build by videodatabase info.
This proposal adds one explicit description of such a section, `PlaySection` (start and end time, a number such as a Blu-ray playlist, or both), carried by the item, and lets players say whether they can play it. The first step moves the existing cases over without any change for users, stored data, Python or JSON-RPC. A second step teaches VideoPlayer to play a section by times, building on those EDL cuts, and to start a DVD at a title.

## Why

Some items don't play a whole file, only a section of it. Examples:

- a song that is one track of an audio file split by a CUE sheet
- a chapter of an audiobook
- a Blu-ray title, which is one playlist of the disc
- an episode in a video file that holds several episodes

This document calls it the item's **section**. A section is described by a start and an end time, by a number that the disc itself uses, such as the number of a Blu-ray playlist or a DVD title, or by both, such as an episode that is one stretch of a Blu-ray playlist holding several episodes.

Kodi has no single way to describe a section. Each case reaches the player in its own way:

- `CFileItem::m_lStartOffset` is used for four different things: as a flag that means "resume" (`STARTOFFSET_RESUME`), as a time to start playback at, as the start of a CUE track or chapter within its file, and as the position of a stack part within the whole stack.
- `CFileItem::m_lEndOffset` is used for the end of a CUE track or chapter, and for the end of a stack part within the whole stack.
- PAPlayer can only tell whether a start offset is the start of a CUE track or a resume point by comparing it with the `item_start` property. `CFileItem::IsSamePath()` also uses `item_start`, to tell the tracks of one audio file apart.
- A Blu-ray playlist is chosen through the path, for example `bluray://…/BDMV/PLAYLIST/00800.mpls`. There is no way to start a DVD at a given title.
- VideoPlayer has no end time of its own. For an episode in a file that holds several episodes, `CMultipleEpisodeEdlParser` builds EDL cuts from the episode bookmarks in the video database: one cut removes everything before the episode, another removes everything from the start of the next episode on. The time shown, the duration and the chapters then cover only the episode. This only happens for local and LAN files. Other files start at the episode bookmark and play on into the next episode. In both cases, the episodes in a file share one resume point.

Code that touches one of these has to know all of them, and a new kind of item that is a section has nowhere to put it. Using the proposed `PlaySection` descriptor unifies the logic across media types and players.

## What it touches

- `CFileItem` gets a new field that describes the item's section. It is separate from the field that says where playback starts.
- `IPlayer` gets a method that tells whether a player can play a given section.
- PAPlayer reads the new field instead of the start and end offsets and the `item_start` property. Gapless playback of the tracks of a CUE sheet keeps working.
- VideoPlayer can play a Blu-ray playlist given by its number. Playing a section given by times, and starting a DVD at a title, come in a second step. Playing a section given by times builds on the EDL cuts that VideoPlayer already uses for episodes in a file that holds several.
- The code that describes sections today moves to the new field: the music database and `CSong` (CUE tracks), `CAudioBookFileDirectory` and the audiobook resume point, M3U playlists (the `#EXT-KX-OFFSET` line), `CMusicInfoLoader`, and sorting by position in the file.

Maintainers to notify: player core, music library, video library.

## What breaks

- Code that uses `GetStartOffset()` or `GetEndOffset()` to describe a section has to use the new field instead.
- External players and UPnP renderers keep playing the whole file of an item that is a section, but Kodi no longer saves progress for such an item, because it would be the progress of the file.

## Open questions

None at the moment.

## Proposal

**`PlaySection` describes a section.** It is a small value type in `cores/` with three optional fields: a start time, an end time, and a number. The number is the one the source itself uses for its sections, such as a Blu-ray playlist or a DVD title. A number and times can be set together: the times then count from the start of the playlist or title, as for an episode that is one stretch of a Blu-ray playlist. The number stays a number rather than becoming part of the path: it is the same for every source, whether a local file or an item of a library backend, and only VideoPlayer, which opens the disc, needs to know how a disc names its playlists and titles.

**Each item carries its section.** `CFileItem` gets a `std::optional<PlaySection>`. It is copied and archived with the item. `IsSamePath()` compares it, so two tracks of the same audio file are different items. `m_lStartOffset` then only says where playback starts within the section: either a time, or "resume". `m_lEndOffset` and the `item_start` property are no longer used to describe a section.

**Stacks stay as they are.** Kodi treats a stack as one item, with one resume point over the combined length of all its files. The start and end offsets of the files in a stack are only used inside `CApplicationStackHelper`, to find which file to play for a given time in the stack. A file in a stack is therefore a part of the stack, not a section in the sense of this document.

**The player plays only the section.** This is how PAPlayer already plays a CUE track. Playback starts at the start of the section and stops at its end. The time shown, seeking and the saved progress all count from the start of the section. A resume point is counted from the start of the section, not from the start of the file.

**Players say which sections they can play.** `IPlayer::CanPlaySection(const PlaySection&)` returns false unless a player overrides it. Kodi checks it when it chooses the player (`CPlayerCoreFactory`), and prefers a player that can play the item's section. If the player used can't, such as an external player or a UPnP renderer, it plays the whole file, as it does today, and Kodi saves no progress for the item: the progress of the whole file isn't the item's progress.

**First step:** `PlaySection`, the new field on `CFileItem`, and `CanPlaySection()`. CUE tracks, audiobook chapters, M3U offsets and PAPlayer move to the new field. VideoPlayer plays a Blu-ray playlist given by its number. Disc items of the video database keep their Blu-ray playlist paths, and the number is used for items that don't have such a path, until the video database fills in sections (see "Later"). Python add-ons can't set a section yet; `ListItem.setSection()` follows once an add-on needs it.

**Second step:** VideoPlayer plays a section given by times by turning it into EDL cuts, the same way it already plays an episode in a file that holds several: one cut before the start of the section, and one cut after its end. VideoPlayer already leaves cut time out of the time shown and the duration, and shifts the chapters, so the progress bar covers only the section. Cuts made from a section apply to every file, not only to local and LAN files. What still needs checking is that external subtitles, bookmarks and stream details work within the section, and that an item counts as watched based on the length of the section. VideoPlayer can also start a DVD at a title.

**Later, by the video library maintainers:** the video database fills in the section of an episode in a file that holds several episodes, and of an episode on a disc. For episodes in a file, this replaces the cuts that `CMultipleEpisodeEdlParser` builds from the episode bookmarks. Where such an episode ends is already settled by that parser: at the start of the next episode in the file, or at the end of the file. How the one resume point that the episodes of a file share today is split among them is up to the video database: PR #29071 gives each version a resume point of its own, and its upgrade drops the shared one.

## Options and trade-offs

- **Keep using the start and end offsets, and add a property for the end of a video section.** This is the smallest change. But it adds yet another meaning to the offsets, and every player and every caller still has to work out which meaning applies.
- **Pass the section only in `CPlayerOptions`.** Players would get the section directly. But gapless playback (`QueueNextFile()`) doesn't receive player options, and the item needs to know its section anyway, for `IsSamePath()` and for sorting. Storing the section on the item covers all of these.
- **Don't play an item whose section the player can't play.** No wrong progress would be saved. But external players and UPnP renderers play such items today, so users of these players would lose them. Playing the whole file without saving progress keeps them working.

## Could it be isolated?

No. This is how the player core is told what to play, so it belongs in core.

## Merge plan

1. `PlaySection`, the new field on `CFileItem`, and `CanPlaySection()`. CUE tracks, audiobook chapters, M3U offsets and PAPlayer move to the new field. VideoPlayer plays a Blu-ray playlist given by its number. Behaviour doesn't change.
2. VideoPlayer plays a section given by times through EDL cuts, and starts a DVD at a title.
3. Later, by the video library maintainers: the video database fills in the section of episodes, instead of `CMultipleEpisodeEdlParser` building cuts from the episode bookmarks.

## Proof of concept (optional)

Branch `feat/play-part` (not pushed yet).

## History

- 2026-12-23: Initial proposal.
- 2026-12-24: A section can have a number and times together. A player that can't play a section plays the whole file without saving progress, instead of not playing the item. Open questions answered. Renamed from "part" to "section", because Kodi already calls each file of a stack a part.
