# Browse model and identity

## Nodes and the listing call

Whatever the user opens in the library, Kodi asks the backends for a listing in the same way. Opening a TV show asks for the seasons of that show. Opening "Movies › Genres › Action" asks for movies, narrowed to the genre Action. A widget of in-progress episodes asks for episodes, narrowed to those in progress and sorted by when they were last played. So every listing is one kind of request: "give me the children of this kind, within this node, narrowed by this query, in this order, this page (limit/offset) of them".

Everything that can be opened or listed is a **node**: an item such as a movie or an episode, and also everything that holds or groups items, such as a set, a TV show, a season, an album, a genre or a person. A node is described by three things:

- its **kind**: what it is, such as a movie, a season, a genre or a person;
- its **reference**: which one it is (see [Item references](#item-references));
- its **parent**: the node it was reached from, such as the TV show of a season.

The query of a listing is a `CLibraryQuery`, the same rules that smart playlists save.

**Children are the immediate children** of the parent, unless the request is marked *recursive*. A recursive request lists the nodes of its kind anywhere within the parent, at any depth, such as every episode of a TV show. Going deeper is always a deliberate request. A backend may have structures of its own, and Kodi never assumes that a listing reaches into them.

A backend that can't answer a recursive request refuses it. Kodi then walks the tree itself, one level at a time, with plain requests for the immediate children. It then sorts and pages the items it collected, as it does for listings merged from several backends.

**Every backend has the same two calls, and both are required** (see [Library backends](backends.md#the-interface)):

- **A listing:** the children of a node, or only the items with given ids, such as several items that changed at once.
- **One item by its reference,** with the same detail sets. Kodi uses it wherever it needs exactly one item: an item that changed; the node a listing is about, which gives the listing its name (see [Paths](paths.md#a-listing-is-named-after-its-node)); the item an info dialog shows with all its details.

How a backend answers either call is its own business. It may answer a request for one item from its cache, with one request to its server, or with its own listing by id.

Examples of listing requests:

| What the user opens | Kind | Parent | Query, sort, page |
|---|---|---|---|
| Movies › Titles | movies | none | sort by title, items 0–199 |
| Movies › Genres › Action | movies | none | rule `genre is Action` |
| a TV show | seasons | the show | |
| a TV show's "All seasons", or the show flattened | episodes | the show, recursive | |
| In-progress episodes | episodes | none | rule `inprogress = true`, sort by last played |
| several changed movies | movies | none | ids `4711`, `4712` |

The properties of a node, a listing request and a request for one item:

**Node**

| Property | Value | Description |
|---|---|---|
| kind | a media type or a facet | what it is: `movie`, `season`, `category`, `person`, `year`, … |
| reference | [reference](library-model.md#reference), optional | which one it is; nodes without an identity of their own, such as a year, have none |
| parent | node, optional | the node it was reached from |

**Listing request**

| Property | Value | Description |
|---|---|---|
| kind | a media type or a facet | what is listed: `movie`, `episode`, `person`, `category`, `year`, `role`, `variant`, `tag`, `extra`, … |
| subtype | text, optional | the name below a facet: the role of people, the type of a category or of a variant label |
| media type | media type | the type the listed items are, or for values are of: `movie` for the genres of movies |
| parent | node, optional | whose children are listed; none for the top level |
| recursive | true or false | whether nodes anywhere within the parent are listed, not just its immediate children |
| relation | children; or extras or related items, optionally of one related type | what of the parent is listed; children unless said otherwise |
| query | `CLibraryQuery`, optional | the rules that narrow the listing, as smart playlists save them |
| sort | sort method and direction, optional | |
| page | start and end, optional | |
| ids | list of text, optional | only the items with these ids, such as several items that changed |
| details | list of detail sets | what the items carry beyond the base set (see below) |
| details only | true or false; false unless set | Kodi has the items and their base data already and needs only the detail sets asked for (see below) |

A backend answers with the listed records. In a listing of extras or related items, each record comes with its related link to the parent, with its related type and position (see [library model](library-model.md#model-reference)). The backend also answers with the total of the listing if the request had a page or a limit and the backend knows it (see "The total of a listing and of its values"). Or it refuses the whole request.

**Request for one item**

| Property | Value | Description |
|---|---|---|
| reference | [reference](library-model.md#reference) | the item asked for |
| details | list of detail sets | as for a listing |

A backend answers with the item's record, or with nothing if it doesn't have the item.

## What a listed item carries

A listed item carries a **base set**, plus the **detail sets** the caller asks for.

The base set is the [record](library-model.md#record) without its detail sets:

- its reference and its holders, each with the item's position below it;
- the common metadata: title, sort title, original title, description, the dates, duration, the default score of its ratings (such as IMDb's 7.8), user rating, and its content ratings (who it is suitable for, such as "PG-13" or "Explicit");
- its type metadata and its categories;
- the people in the main role of its type, which every listing shows: the artists of an album or a song;
- progress, the source and "has links".

For example, a listed movie carries its title, its plot (description), when it premiered (began), its runtime (duration), its genres (categories), its default score, user rating, content ratings and progress; a listed album carries its title, its album artists, its release date (began), its genres and its album type.

Detail sets are larger parts of an item that not every listing needs. They are named in the library model's terms and are the same for every media type that has what they hold:

| Detail set | What it holds |
|---|---|
| `art` | the item's images. Kodi only loads art for the items a window actually shows |
| `people` | everyone credited on the item, in every role: the actors with their characters, the directors and writers of a movie, the composer and conductor of a song |
| `ratings` | the scores of every rating source, besides the default one of the base set |
| `tags` | the item's tags |
| `externalids` | the item's ids in external databases |
| `streamdetails` | the video, audio and subtitle streams of what the item plays |

Related items are a listing of their own (the relation "related"), not a detail of the item, and where an item starts in a file holding several belongs to its source. Other detail sets come when a caller needs them.

Kodi's callers already ask for details. JSON-RPC `Files.GetDirectory` asks by the properties a client wants, and the movie assets node asks for stream details. A request names the detail sets it needs, and a backend may always answer with more. For example, the info dialog of a movie asks for one item with `people` and `streamdetails`, while the listing of movie titles asks for the base set only. A backend that has a detail set for free, such as a server that sends the ids of an item's images with every item, includes it anyway, and Kodi asks only for what an item lacks.

**Details only.** Where Kodi already has the items' base data, it asks only for what they lack. A window, for example, lists its visible items once more by their ids, with the detail sets they lack, such as `art` and `streamdetails`, and marks the request "details only". A backend may then answer each record with just its reference and the requested detail sets, and skip the base set. Kodi takes only those detail sets from the answer. A backend that ignores the mark and answers complete records is still correct.

### The art of an item's parents

An item also carries the art of the items that hold it. Each image is named with the holder's type as a prefix: a song carries its album's thumb as `album.thumb` and its artist's fanart as `artist.fanart`, and an episode carries `season.poster` and `tvshow.fanart`. The prefix keeps several holders apart, so an episode can show its season's poster and its show's fanart side by side. It also keeps an item with several holder types unambiguous, such as a song with an album and an artist. These are the names skins already use and the local databases already give.

When an item has no art of a type, it may show that art of a holder instead, but only for the art types the type structure declares for that holder (see "Type structure").

- a song without a thumb shows its album's thumb (`album.thumb`);
- a song, an album or a music video without fanart shows its artist's fanart (`artist.fanart`);
- a season or an episode without fanart shows its TV show's fanart (`tvshow.fanart`), an episode its season's first (`season.fanart`).

Any other art of a holder isn't shown as the item's own. An album without a poster doesn't show its artist's poster. Kodi goes up one holder at a time, and for an item with several holder types it follows the order in which they are declared (for a song, the album before the artist). So a song without fanart skips its album, which declares no fanart for songs, and shows its artist's. Kodi sets these as art fallbacks, so the item's own art always comes first.

The holders' art stays on the item under its prefixed name either way. A skin that wants an album wall of artist pictures asks for `ListItem.Art(artist.poster)` explicitly, as skins ask for `tvshow.poster` and `season.poster` today. The choice of which holder's image to show, beyond the declared fallbacks, is the skin's.

The holders' art comes from two places:

1. **The backend** sends it with the item. Media servers already have it on every item (Jellyfin's `AlbumPrimaryImageTag`, `ParentBackdropImageTags`, …). This works in every listing.
2. **Kodi** resolves it, once an item carries the references of its holders. For the items that lack a holder's art, Kodi asks in the background after the listing is shown: one request per backend and holder type for all the holders in the listing, and it caches the answers. In a listing of a holder's children, such as the songs of an album, Kodi already has the holder.

With custom types, a skin can't know the names of the holder types. For generic views, Kodi therefore also offers `parent.<art type>`: the art of that type of the nearest holder that has it, under a fixed name, whatever the declaration says, as the skin asks for it by name. A song's `parent.thumb` is its `album.thumb`; an episode's `parent.fanart` is its `season.fanart`, or else its `tvshow.fanart`. This needs no new data, only the name.

### The total of a listing and of its values

The **total** of a listing is the number of items its request matches, without the page or limit. A widget showing 25 recently added albums shows 25 items out of a total of 300.

- **A listing with a page or a limit** carries its total where its backend knows it, as media servers give it with every page.
  - A backend that doesn't know the total leaves it out, and Kodi doesn't ask for it.
  - Without a page or limit, the total is the number of items listed, and Kodi counts them itself.
  - When Kodi pages a listing itself (a recursive request that a backend refused, or a listing merged from several backends), the total is what Kodi collected, or the sum of the backends' totals when every backend gave one.
  - A listing of values merged by name has no total, because the backends' totals would count shared values twice.
- **A value carries the total of the listing it leads to.** People, roles, genres, studios, tags, years, sets and variant labels each lead to the items of the request's type that have the value, under the same parent, query and role.
  - A director in the directors of movies carries the number of movies they directed, not everything they are credited on. A genre of albums carries its number of albums.
  - A listing that leads nowhere, such as the people credited on an item, has no totals.
  - A value merged by name across backends carries the sum of its members' totals when every member has one.

The total of a value is a detail called `total`, because counting can be expensive for a server. Kodi asks for it where a view shows it: in the people of video sections, which show it as `ListItem.Appearances`, as the local library does today. A backend that can't count exactly that number leaves the total out, and Kodi then shows none. Kodi never shows 0, or a number counted differently, such as all of a person's items in any role in the listing of the directors of movies.

## Item references

An item reference is `{backend instance, MEDIA::TYPE, id (string)}`, plus the external ids the backend knows (IMDb, TMDB, TVDB, MusicBrainz). For example:

| Part | Value |
|---|---|
| backend instance | `library.backend.mediaserver/srv-4f2a.anna` |
| type | `movie` |
| id | `4711` |
| external ids | `imdb: tt0117731`, `tmdb: 199` |

The id is the backend's own, and it is only unique within its instance. Paths are built from the reference (see [Paths](paths.md)).

## People

**Anyone credited on an item is of one kind, `PERSON`.** This includes actors, directors and writers, composers and conductors, and the artists of music, among them bands and orchestras. What someone did is the **role** on the link between the person and the item; it isn't a kind of person.

- **The roles are one vocabulary for every content type.** Like every declared name, they are lowercase identifiers: `actor`, `gueststar`, `director`, `writer`, `producer`, `artist` (of a song or a music video), `albumartist` (of an album), `composer`, `conductor`, `orchestra`, `lyricist`, `arranger`, `djmixer`, `remixer`, …
  - Users see the localized label of a role, or the identifier for a role that Kodi doesn't know.
  - Role names match regardless of case. A smart playlist's `role is Composer` and a backend's `composer` are the same role, and the names stored in the local music database (`Composer`) are simply its own spelling.
- **An artist isn't a kind of its own.** An artist is a person in the role `artist` or `albumartist`, and the albums of an artist are the albums the person is the album artist of.
- **A person is a node with an identity.** A backend gives a person by its reference, like any item.
- **What belongs to one credit is on the link, not on the person**, such as the character an actor plays or the order of the cast.
- **A person may say what it is**, if its backend knows: a person, a group, an orchestra, a choir, a character or something else. These are the types of MusicBrainz, which Kodi's music database already keeps. The GUI uses this to choose what to show, for example born and died for a person, formed and disbanded for a group. It isn't a kind of its own, because a group is credited like a person, and many sources don't know the type.

The name `PERSON` is open for discussion. It is the name Kodi already has, but it reads oddly for bands and orchestras. Alternatives are `CONTRIBUTOR` (anyone credited on an item, as in the music library's "All contributors") and `AGENT` (the term that data models such as FOAF use for a person or a group).

A person is the parent of the items it is credited on: those items are listed below the person, although the person doesn't contain them the way a show contains its seasons. What a person did, and who did what on an item, is listed with four requests, which are the same for every content type:

| Request | Lists | Example |
|---|---|---|
| kind role, of a type | the roles people have on items of that type | the roles of movies: Actor, Director, Writer |
| kind person in a role, of a type | the people in that role on items of that type | the directors of movies, the artists of albums |
| kind of a type, parent a person, in a role or in any | the items the person has that role on, or any role | the movies someone directed, the albums of an artist, someone's filmography |
| kind person, parent an item, in a role or in any | the people credited on the item in that role, or in any | the album artists of an album, the cast of a movie, the artists of a song |

In the last two requests, the role is a rule like any other rule that narrows a listing; it isn't part of the parent. Each listed person or item comes with its person link: the role, and where they apply its label, such as the character an actor plays, and its position (see [library model](library-model.md#link)). Without a role, the third request lists a person's filmography, and the fourth lists everyone credited on the item. Asked recursively, the third request also lists what is within the items, as for any node. For example, the songs of an artist are the songs the person is credited on, plus the songs of the albums the person is the album artist of.

The node of a person without a type lists the types of the items the person is credited on, such as movies, shows and songs. Each of them leads to the third request for that type. Kodi builds this list from the generic requests: for each type, it asks whether the person has at least one item of it, just as it asks whether a role has people. No backend needs a request of its own for it.

The members of a band fit the third request without anything new: kind person, parent the band, in the role `member`. Being a member is a link between two persons, not a band containing persons, because a person can be in several bands and have a career of their own. No backend gives members yet, so this is a possible later addition; only the role is reserved.

How a backend stores the people of its library is its own business. The local databases keep music artists and video people in separate tables, and Jellyfin has music artists as items and everyone else as people of items. Each backend gives them to Kodi as persons with roles. How a person is shown is the GUI's choice, by section and role: as an artist in the music library, and as cast in the video library.

## Categories and tags

**Categories** are typed values that items carry: genres, studios, countries, moods, the platform of a game. A category is a kind of value that can be identified by something other than its text, such as an external id, even where a backend gives none. TMDB and MusicBrainz have ids for genres, studios and labels, and ISO has codes for countries. **Tags** are free labels, usually set by the user, and identified only by their text.

- **A category type is declared once** and means the same in every content type, just as an item type name does: a genre is a genre for movies and for music.
  - Each content type names the category types its items carry, in the order skins show them. A value of a type that its content type doesn't name is left out.
  - A declaration gives the type's name and its label. It doesn't name id types, because a value merges with another by any external id the two share.
- **Carrying and browsing are separate.** A content type is browsed by every category type it carries, unless it says otherwise. Music, for example, carries moods and styles but has no node for them.
- **A value** has its type and its text, and optionally the backend's id of it, external ids and art (such as a studio logo).
  - Values from several backends merge by an external id they share, otherwise by type and text.
  - Nothing is stored on a value, so merging by text can't send progress or edits to the wrong item. Items and people are different: they merge by external id only.
- **The text is the value as the backend reported it,** never a label that Kodi translated for display. A backend without ids identifies its values by their text, so a changed text is a different value to it.
- **Tags** have no type and no declaration besides their node, and they merge by text. Adding a tag to an item, or removing it, is a write of its own.
- **Kodi's category types** are `genre` (movies, TV shows, music videos, music), `studio` (movies, TV shows, music videos), `country` (movies), and in music `recordlabel`, `mood`, `style` and `theme` (albums), which are carried but not browsed. Skins keep their labels: a category of a type that Kodi has a field for fills that field (`ListItem.Genre`, `ListItem.Studio`, `ListItem.Country`). Later, `ListItem.Category(type)` shows a category of any type.

## What skins get

Skins decide what to show by what Kodi tells them about a listing and its items. They get the terms of the abstraction by their names, next to the labels they use today, which keep working. A skin can move to the new labels where it wants the generic answer, and keep its old conditions for the paths of the local library.

| Term of the abstraction | Of | Skin information | Today's labels, kept |
|---|---|---|---|
| content type (the section a listing belongs to) | listing | `Container.ContentType`: `movies`, `tvshows`, `music`, `x-homevideos` | path conditions (`videodb://movies…`, `media://movies/…`) |
| kind listed: a media type or a facet | listing | `Container.Kind`: `movie`, `category`, `year`, `role`, `variant` | `Container.Content` (`movies`, `genres`, `videoversions`, …) |
| the name below the facet: a role, a type of category or of variant label | listing | `Container.KindSubtype`: `director`, `genre`, `edition` | `Container.Content(directors)` |
| the node a listing is about (its parent) | listing | `Container.NodeType`, `Container.NodeTitle`, `Container.NodePath` (its identity path) | `Container.ShowTitle`, `Container.ShowPlot` of shows |
| the backend of a listing; none for a combined listing | listing | `Container.Backend`, `Container.BackendName`, `Container.BackendIcon` | — |
| reference | item | `ListItem.Backend`, `ListItem.BackendProvider`, `ListItem.BackendName`, `ListItem.BackendIcon`, `ListItem.LibraryPath` | `ListItem.DBID` (local items only), `ListItem.DBType` |
| capabilities, and a change waiting for its backend | item | `ListItem.Can(capability)`, `ListItem.IsUpdating(aspect)` | — |
| variants: hint, labels, default | item | `ListItem.HasRelations(variants)`, `ListItem.VariantName`, `ListItem.IsDefaultVariant`, later `ListItem.VariantLabel(type)` | `ListItem.HasVideoVersions`, `VideoVersionName`, `IsDefaultVideoVersionName` |
| holders' art | item | `parent.<art type>` (custom types, T.6) | `tvshow.poster`, `album.thumb`, … |
| relations: holders, related items | item | `ListItem.Relations(filter)` (the path of the item's relations, for a list's `<content>`), `ListItem.HasRelations(filter)` | `ListItem.SetId` with a `videodb://` path (local movies only) |
| the total of the listing a value leads to | item | `ListItem.TotalItems` | `ListItem.Appearances` of people |
| the total of a listing, without page or limit | listing | `Container.TotalItems` | — (`Container.NumItems` is the number listed) |
| play method of the playing option | player | `Player.PlayMethod` | — |

**Relations of an item.** An item's relations are a listing of the target items themselves: its holders (the set of a movie, the TV show of an episode, the album of a song) and its related items (a sequel, a soundtrack). Each entry is an ordinary item of its own type, so it plays, shows its info or opens as anywhere else, and it carries the relation it is listed for, such as `set` or `sequel`. `ListItem.Relations(filter)` gives the path of this listing, all relations or only those of the filter (`ListItem.Relations(set)`, `ListItem.Relations(sequel,prequel)`), so a skin can place as many lists as it wants, each with the relations it wants, in the order it wants. A button per relation would need a control id for each relation, which related types declared by add-ons can't have. `ListItem.HasRelations(filter)` tells whether the item has relations from what the item carries, without asking the backend: holders by type, and the kinds of links its "has links" names (`related`, `extras`, `variants`). Whether it has related items of a specific type, such as sequels, is known only once the listing answers.

The values are the names of the abstraction: the declared ids of content types, kinds and their subtypes, as paths name them. The content names in Kodi's vocabulary (`Container.Content`) stay for what skins already know. For a listing that skins don't know yet, Kodi gives the nearest content name where the local library has one (variants of videos as `videoversions`), until skins know the generic kind.

## Content types

What a backend serves is declared and organised by **content type**, not by Kodi's UI sections (`video`, `music`). Servers organise their libraries the same way: the libraries of Jellyfin, Emby and Plex are movies, TV shows, music, music videos, home videos, photos, and so on. A server with only movies shouldn't be asked for TV shows, shouldn't show TV show nodes, and shouldn't take the TV shows off their local paths.

- **Kodi's content types** are the combined `media://` sections: `movies`, `tvshows` (with seasons and episodes), `musicvideos`, and `music` (albums and songs, and their artists as people in a role). Kodi knows their group (see below), nodes, fields and sort methods.
- **Declared and present content types are different.** The add-on declares the content types it *can* serve in its `addon.xml`, such as `content="movies tvshows"`. What an instance actually *has* is learned at runtime: Kodi asks when the instance connects, and change notifications keep it current. A Jellyfin server with only a movies library shows no TV show nodes.
- Kodi asks a backend only for content types it serves and has. Whether a content type is "local only", and so keeps the paths of the local library (see [paths](paths.md)), is decided per content type.

## Media groups

A **media group** is the kind of media a content type is. Kodi's groups are `video`, `audio`, `picture` and `game`, and type add-ons can declare more (see [Custom media groups](#custom-media-groups)). A group decides *where* Kodi shows a content type, not *how* its items play.

- **Kodi's content types have a built-in group:** movies, TV shows and music videos are video, and music is audio. (This is `MediaGroup` in `library/LibraryNode.h` and `CMediaPath::GroupOf()`. Picture and game join with their first content types.)
- **Groups are used for:**
  - which window and library nodes show a backend: `library://video/` lists the backends with a video content type, and `library://music/` those with an audio one;
  - conditions in the style of `Library.HasContent`;
  - settings such as default views and sort orders;
  - skins choosing views and features.
- **Playback doesn't follow the group.** The source of each item carries a MIME type, and Kodi picks the player, the picture viewer or RetroPlayer from it. A content type can be in more than one group, such as Jellyfin's "home videos and photos".
- **The group is called "audio", not "music",** because audiobooks and podcasts are audio but not music. The groups are a type of their own rather than Kodi's `MediaSection`. `MediaSection` covers sources and windows (video, music, pictures, programs, files, games), and its "music" is kept in users' `sources.xml`. The music window and library show the audio group.
- **Custom content types declare their groups** in their type declaration (see below).
- **Kodi had no such map before.** `MediaSection` is a fixed list, and the windows and the `library://video/` and `library://music/` roots are tied to it in code. Groups are declared, like content types, so a new kind of media needs no change to that list.

### Custom media groups

A type add-on can declare a group of its own, for a kind of media that fits none of Kodi's groups, such as books. A group is declared once and named like custom types: its name starts with `x-` and is unique across type add-ons. The name is a stable API, because it ends up in saved paths. Content types of any type add-on can then name the group.

```xml
<addon id="library.type.books" name="Books" version="1.0.0" provider-name="…">
  <extension point="kodi.library.types">
    <group id="x-books" label="30200" icon="resources/books.png"/>
    <contenttype id="x-audiobooks" group="audio x-books" label="30201">
      <itemtype id="x-audiobook"/>
    </contenttype>
    <contenttype id="x-comics" group="x-books" label="30202">
      <itemtype id="x-comicseries">
        <holds type="x-comic" shows="progress"/>
      </itemtype>
      <itemtype id="x-comic"/>
    </contenttype>
  </extension>
  <extension point="xbmc.addon.metadata">…</extension>
</addon>
```

Here audiobooks show both in the music library and with the books, and comics show only with the books.

**What a custom group gets from the start**, just like Kodi's groups:

- a library root built from its content types and their nodes (`library://x-books/`), with its own `backends` node (`group="x-books"`);
- the conditions in the style of `Library.HasContent`, so skins can tell whether it has content;
- skins choosing views and features by it.

**What follows with a generic library window:** a window of its own that can show any group, an entry for the home menus of skins, and settings per group such as default views and sort orders. Until then, the content of a custom group is reached through its library nodes and `media://` paths, for example as a widget or a favourite.

Kodi's own groups are declared the same way, by the system type add-on (see below). Their windows stay the existing video, music, pictures and games windows.

## Type structure

Which item types may hold which other types is declared once, for Kodi's types and custom types alike. Core features build on this declaration; it isn't just a detail of custom types.

- **Each item type declares the types it may hold.** A tvshow holds seasons and episodes, a season holds episodes, a set holds movies, and an album holds songs.
  - Only item types take part. People hold nothing; what they did is listed by their role (see People). Media groups don't take part either: `music` and `video` are media groups, not types an item has.
  - Declaring children is what makes a type a collection. `*` declares a collection of any types, such as the folders and box sets of a server, or playlists.
  - A type declares every type it can hold directly. A show holds episodes as well as seasons, for servers whose shows have no seasons. Flattened seasons are only a way of showing a show, not its structure.
- **Extras** are nodes of the item types `extra` and `extrafolder` (see [library model](library-model.md)). `extrafolder` declares what it holds, `extra` and `extrafolder`, rather than `*`, so a change to an extra affects only listings of extras. Whether an item is a folder is part of its type, as for every collection, because Kodi often has only a reference.
- **Each held type comes with the aspects of it that the holder shows.** These are data the holder takes from its children, named as capabilities (`progress`, `userrating`, …). A season, a show, a set and an album show the `progress` of their children (watched counts, in progress). A collection that declares nothing shows nothing. A holder's own data, such as its rating or its title, isn't declared here.
- **Each held type also comes with the art types it takes from the holder** when it has none of its own (see "The art of an item's parents"). A holder that declares none lends no art as a fallback. The holders' art is still on the held item under its prefixed name. Several art types are separated by spaces. Kodi's own types are declared the same way:

  ```xml
  <itemtype id="tvshow">
    <holds type="season" shows="progress" art="fanart"/>
    <holds type="episode" shows="progress" art="fanart"/>
  </itemtype>
  <itemtype id="season">
    <holds type="episode" shows="progress" art="fanart"/>
  </itemtype>
  <itemtype id="set">
    <!-- a movie shows no art of its set as its own -->
    <holds type="movie" shows="progress"/>
  </itemtype>
  <itemtype id="album">
    <holds type="song" shows="progress" art="thumb"/>
  </itemtype>
  <itemtype id="artist">
    <!-- the artist holds its albums, songs and music videos as their credited artist -->
    <holds type="album" art="fanart"/>
    <holds type="song" art="fanart"/>
    <holds type="musicvideo" art="fanart"/>
  </itemtype>
  ```

  A custom type declares its own, such as an event lending its fanart and landscape image to its home videos:

  ```xml
  <itemtype id="x-event" label="30101">
    <holds type="x-homevideo" shows="progress" art="fanart landscape"/>
  </itemtype>
  ```
- **Kodi builds its lookup tables from it** in one place: the media types of the media core, which both the library and the GUI build on. The tables give:
  - the possible parents of a type, and the chains up to the top (episode → season → tvshow);
  - whether a type is a collection;
  - which types a change affects: the changed type and, going up step by step, every type that holds the previous one and shows one of the changed aspects. A change of progress of an episode goes up from episode to season to tvshow; a change of rating of an episode affects episodes only. A change that names no aspects may be of anything, so it goes up along every relation that shows something. Added and removed items always affect the types that hold them, because of counts and empty collections.
- **Core features use the tables** instead of their own type checks:
  - **The folder role.** Whether an item is a folder follows from its type alone. So Kodi gives a collection a folder path (its identity path ends in `/`) and opens it as a listing, and "play all", queueing and context menus need no call to the backend.
  - **Reloading.** A library event carries the types its change affects, so listeners need no lookup. Windows and widgets reload when they list one of those types. An episode marked watched reloads the TV shows widget, whose watched counts come from it; an episode that was rated doesn't.
  - **Acting on a collection through its items**, such as marking a season watched by marking its episodes.
  - **Going up from an item** to its season, show, set or album.
  - **The art of an item's holders:** which art types of which holder an item shows when it has none of its own (see "The art of an item's parents").
- **Listing is unchanged.** Kodi asks for "the children of this node", and the backend may answer with mixed types. An item of a type the parent didn't declare is still listed, with a warning. Its type is in no table, so its changes reload only listings of its own type and `*` collections.
- **The structure is declared on the parent,** so a type add-on can collect the type of another add-on without changing it. Kodi's own structure is a C++ table until its types move into the system type add-on (see below). Custom types declare it in their type add-on.

## Type declarations and custom types

A backend can offer content of types that Kodi doesn't know: home videos, podcasts, audiobooks, photos, a ROM collection, and so on. All types, Kodi's included, are declared in one format by **type add-ons** (extension point `kodi.library.types`). Backends only say which declared content types they serve.

- **One declaration format for a content type.** A declaration gives:
  - the id, the media groups (Kodi's or declared ones), the label and the icon. Every label of the declaration comes from the add-on's `strings.po`;
  - its item types, with their labels and child types (the type structure above; a collection holds other nodes, see [library model](library-model.md));
  - its browse nodes;
  - the sort and filter criteria it supports;
  - the types of labels its variants have, each with the label that names its node (see [library model](library-model.md));
  - the category types its items carry (see [Categories and tags](#categories-and-tags)). Category types are declared once, next to content types, so any content type of any type add-on can name them.

  A sketch of a shared type add-on:

  ```xml
  <addon id="library.type.homevideos" name="Home videos" version="1.0.0" provider-name="…">
    <extension point="kodi.library.types">
      <!-- a category type, declared once; any content type can name it -->
      <category type="x-occasion" label="30110"/>
      <contenttype id="x-homevideos" group="video picture" label="30100" icon="resources/homevideos.png">
        <!-- an event holds home videos and shows their progress (watched counts) -->
        <itemtype id="x-event" label="30101">
          <holds type="x-homevideo" shows="progress"/>
        </itemtype>
        <itemtype id="x-homevideo" label="30102"/>
        <!-- the kinds it is browsed by, each a node named after it: its item types and Kodi's facets;
             the people of a role below "role", the labels of its variants below "variant" -->
        <node lists="x-event" label="30105"/>
        <node lists="x-homevideo" label="30106"/>
        <node lists="year" label="30107"/>
        <node lists="role" label="30108"/>
        <node lists="variant" label="30109"/>
        <node lists="tag" label="30111"/>
        <!-- the category types its items carry, in order; each browsed unless browse="false" -->
        <category type="genre"/>
        <category type="x-occasion"/>
        <!-- the ways its variants differ besides their streams, in order; a variant has a label for each -->
        <variant type="occasion" label="30103"/>
        <variant type="cut" label="30104"/>
        <sort>title dateadded date</sort>
        <filter>title date tag</filter>
      </contenttype>
    </extension>
    <extension point="xbmc.addon.metadata">…</extension>
  </addon>
  ```
- **Kodi's own types** are declared the same way, by a system add-on called `kodi.library.types`. It ships with Kodi, is required (it can't be disabled) and is versioned with the code, like `xbmc.python`. Its declaration drives browsing and presentation. The meaning that code relies on stays in typed C++ (`MEDIA::TYPE`) and must match the declaration: the next episode, resuming, scrapers, JSON-RPC methods, and skins' `Container.Content(movies)`. The C++ section table of `CMediaPath` is that declaration until it moves into the add-on.
- **Custom types** come from type add-ons too. A type add-on is either a shared one that several backends import, such as `library.type.homevideos`, so that a Jellyfin add-on and a Plex add-on mean the same home videos; or a `kodi.library.types` extension in the backend's own add-on, next to `kodi.library.backend`. Types can't be declared inside the backend extension, so there is only one code path.
- **The collection role is per item type.** It is declared by the type's child types (see "Type structure") and is part of the type add-on's stable API. Kodi knows from a reference alone whether an item is a folder, even when the backend is offline or the path is a saved favourite. Servers are consistent per type too: in Jellyfin, `Series`, `Season`, `MusicAlbum`, `BoxSet` and `Folder` are folders. A backend whose items of one kind differ in this uses two types (`x-album`, `x-photo`). Extras and movies in several parts aren't children: they are relations, variants and sources.
- **Names.** The names of custom content types, item types and media groups start with `x-` (`CUSTOM_TYPE_PREFIX`), so they can't clash with a type Kodi adds later; Kodi's own names never start with it. A name is unique across type add-ons. Kodi uses the first declaration of a name and ignores any other, with a warning. Repository review keeps names unique.
- **An item type name means one thing, across every content type and group.** Item types aren't namespaced by content type: references and identity paths (`…/items/<type>/<id>/`) name only the type, and the type structure is declared once per type. So a photo album isn't an `album`, which is Kodi's music album and holds songs. It is a type of its own, such as `x-photoalbum` (or `photoalbum`, if Kodi adopts pictures). Kodi's existing names (`album`, `artist`, `song`, `set`, …) stay as they are, because skins, JSON-RPC, smart playlists and saved paths use them. A new type takes a name that is still free.
- **Every declared type is combined across the backends that serve it** (`media://x-homevideos/…`), like Kodi's own types. With one backend, the combined view shows that one. As always, there are also views per instance (`media://backends/<provider>/<instance>/content/x-homevideos/…`).
- **Type add-ons are a stable API.** Node names and type names end up in saved paths (favourites, widgets, playlists). So a new version may add nodes, item types and criteria, but it may not rename or remove them.
- **Promotion.** If Kodi adopts a common type later, its declaration can name the custom type it replaces as an alias, so old `x-` paths keep working.
- **In C++,** `MEDIA::TYPE` stays the core's type. A custom type is `TYPE::CUSTOM` with its name, carried by `MEDIA::MediaType` in item references, kinds and requests. Names appear only at the edges: in paths, in Python and in skin labels.
- **Sort and filter criteria are declared per type.** Custom types need this, because Kodi has no fields for them. It can also extend Kodi's default set, such as a type add-on for a server that can sort by "critic rating". Kodi offers the declared criteria in sort menus and in the filter dialog, and the query carries the declared field names. A backend still applies every rule or refuses the request.
- **Skins** choose views and features by the item's MIME type, its group (`video`, `audio`, `picture`, `game`) or its media type (`movie`, `tvshow`, `season`, `x-homevideo`, …).

| Building block | For custom types |
|---|---|
| Declarations | type add-ons (`kodi.library.types`); Kodi's own in a required system add-on |
| Media groups | Kodi's (`video`, `audio`, `picture`, `game`) or declared `x-` groups |
| Server views (`…/<instance>/views/<view-id>/…`) | the structure is the backend's; Kodi only displays it |
| Identity paths (`…/items/<type>/<id>/`) | Kodi's type names and declared `x-` names |
| Browse paths | the declared nodes, each named after the kind it lists (`movie`, `category`, `person`, `variant`); special lists (recently added, in progress) are queries, not paths |
| Children | a collection declares its child types (or `*`); listed by "children of this node", possibly of mixed types |
| Playback | `ResolveSource()` and Kodi's existing chain; the source description carries a MIME type, so Kodi picks the picture viewer, RetroPlayer or a player |
| Merging | only by external ids of that type; without them, never |
| Capabilities, progress, notifications, busy state | independent of the media type |
| Metadata | the record's common metadata, and the type metadata fields the type add-on declares ([library model](library-model.md)) |
| Combined views, special listings | every declared type |
