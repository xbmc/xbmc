# Library model: storage, model, presentation

Today the local library mixes three things: how items are stored (tables), what they are (movies, versions, people, sets) and how they're shown (`videodb://` paths that mirror the tables, `CFileItem`s carrying database ids). With several backends these need to be separate:

```mermaid
flowchart LR
  subgraph S["Storage (each backend's own business)"]
    DB[(video / music database)]
    MS[(media server)]
    UP[(UPnP server)]
  end
  subgraph M["Library model (what crosses the backend boundary)"]
    N["nodes: items and collections<br/>identity, metadata, variants, sources, links"]
  end
  subgraph P["Presentation (Kodi)"]
    V["media:// tree, library nodes, combined views,<br/>version list or chooser, CFileItem, ListItem.*"]
  end
  DB --> N
  MS --> N
  UP --> N
  N --> V
  V -- "edits (one change set per item)" --> N
```

- **Storage** is each backend's own business. Kodi core doesn't care whether an item is a row in a table, an item on a server or a file on a disc.
- **The model** is the shape in which backends answer Kodi, and the shape that edits are made in. It consists of nodes that have an identity, metadata, variants, sources and typed links to other nodes.
- **Presentation** is Kodi's business: the paths, the views, and which relations are shown and how. For example, Kodi decides whether the versions of a movie are shown as a list or in a chooser, as the existing "flatten versions" setting does today. Backends have no say in this.

## Records

The data of a node is called a **record**. A record is generic: it is not a wrapper around `CVideoInfoTag` or `CMusicInfoTag`. This way new types and custom types, such as pictures, books or games, fit into the model without new fields. A record has these parts:

- **Common metadata** is what any node can have: a title, a sort title, an original title, a description, three dates, a duration, ratings by source, a user rating, content ratings and art. The description is a movie's plot, an album's review or a person's biography. The three dates are `began` (premiered, first aired, released, born, formed, taken), `ended` (the end of a TV show, died, disbanded) and `added`.
- **Type metadata** is what only one type has, such as the tagline of a movie, the type of an album, the lyrics of a song or the gender of a person. Kodi's own types have fixed fields. A custom type has the fields that its type add-on declares.
- **Categories and tags.**
- **Links** to other nodes that the record carries itself: the people credited on it with their roles, and its holders.
- **Progress**, **variants** and **the source**, described below.
- **Has links**, for listings: which other links the node has, such as variants, extras or children, and how many if the backend knows. The nodes at the other end of these links are listed on request.

### Holders

The holders of a node are the items that hold it: the season holds an episode, the TV show holds a season, and the album holds a song. A record names its holders by their references, and with their titles if the backend has them.

- A backend must name the **direct holders** of a node, of every holder type that the type structure declares. An episode names its season, and a season names its TV show. A node can have several holders of one type, such as a movie in two sets or a song by two artists. Where Kodi needs only one of them, such as for the art of a holder, it takes the first one named.
- A backend may also name the **holders further up**, such as the TV show of an episode. These are true relations of the model, and they save Kodi requests. A backend that has them at hand anyway, such as a server that sends the series name with every episode, should give them.
- The backend gives the holders, not Kodi, because only the backend knows them in every listing. In "recently added", in a search or in a smart playlist, the parent of the listing isn't the holder of the items.
- **A holder carries the node's position below it**: the episode number below the season, the season number below the TV show, the track number below the album. So the position shows in every listing, such as "recently added", and not only in a listing of the holder's children.
- Kodi fills in what is missing. For example, it gets the TV show of a season, or the missing title of a holder, by asking for the holders by their references. It asks once per backend and holder type for a whole listing, and caches the answers.

### Progress

Progress is what the user did with an item. It is described in terms that fit every type, including types that aren't played:

- how often the user finished it: a movie watched, a song played, a book read, a picture viewed;
- when the user last used it;
- where the user stands in it: a current position, and the length that position was taken against.

The current position and the length are measured in the unit of the item's type: seconds for video and audio, pages for a book, and children for a picture album that is viewed in order.

Progress belongs to the node that is played. An audiobook in a single file has one position in the whole book, and its chapters are sections of that file. An audiobook with one file per chapter has progress on each chapter, and the book, as the chapters' holder, counts how many of them are finished.

### Common metadata by type

How the common metadata maps to some types:

| Field | Movie | TV show | Episode | Album | Song | Person | Picture (custom) |
|---|---|---|---|---|---|---|---|
| title | title | title | title | title | title | name | title |
| sort title | sort title | sort title | | | | sort name | |
| original title | original title | original title | original title | | | | |
| description | plot | plot | plot | review | | biography | caption |
| began | premiered | first aired | first aired | release date | | born, formed | date taken |
| ended | | ended | | | | died, disbanded | |
| added | date added | date added | date added | date added | date added | | date added |
| duration | runtime | | runtime | | duration | | |
| ratings | by source | by source | by source | by source | by source | | |
| user rating | ✓ | ✓ | ✓ | ✓ | ✓ | | ✓ |
| content ratings | ✓ | ✓ | ✓ | ✓ | ✓ | | |
| art | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |

A content rating says who an item is suitable for. It is either an age rating by a rating board, such as "PG-13" or "FSK 12", or an advisory label, such as "Explicit" or "Clean" on an album or a song. Content ratings are common metadata because they apply to every video item, an episode as well as its TV show, to music, and to games and apps.

An item can have several content ratings, one per rating system: a movie is rated by the MPA in the US and by the FSK in Germany, and a game by PEGI and the ESRB. Each content rating names its rating system if the backend knows it. Otherwise it names the country it applies to, because a country and the type of an item pick one system: a movie in the US is rated by the MPA, a TV show in the US by the TV Parental Guidelines. If the backend knows neither, the content rating is only its value. One of them can be the default, the one Kodi shows when it can't pick the one for the user's region.

**Rating systems are declared by add-ons,** not by the backends. A rating system add-on declares, for each system, its id, the region it applies to, the media types it rates, and its values in order, each with the minimum age it stands for, or as an advisory without an age. Kodi installs the rating system add-ons of the user's region automatically, as it installs language add-ons. With these declarations Kodi can show the rating of the user's system, filter and sort by age across backends, and later offer parental control. Kodi doesn't convert a value of one system into another, such as PG-13 into an FSK rating, because the boards judge differently; it compares them by their minimum ages. A value Kodi can't place stays usable: it is shown and matched by its text.

### Type metadata

The type metadata of Kodi's own types holds only what one type has:

| Type | Fields |
|---|---|
| movie | tagline, outline, top 250 |
| tvshow | tagline, status |
| season | none (its number is its position) |
| episode | the season and episode shown for specials, production code |
| musicvideo | album name, track |
| album | album type (album, single, EP, …), compilation, box set, original release date |
| song | lyrics, BPM, comment |
| person | gender, kind (person, group, orchestra, …), disambiguation, instruments |

Much of what the info tags keep as plain strings becomes generic in the record:

- cast, directors and artists become links to persons;
- season, episode and track numbers become the position below the parent;
- genres, studios, moods, styles and album themes become categories;
- IMDb and MusicBrainz ids become external ids.

### In two steps

The model is introduced in two steps.

1. **The add-on APIs speak the model.** A backend add-on answers in records. Its bridge turns each record into the `CFileItem` that Kodi works with, through one converter that fills the info tags and the library properties of the item. Nothing changes inside Kodi. What add-on authors depend on, the Python API now and the binary API later, has the shape of the model from the start.
2. **Records cross the backend interface.** This is the long-term goal. Backends hand records to the library manager, and the library manager converts them. Features that work on the model inside Kodi need this: folding duplicates, relations through providers, and generic views of custom types. Add-ons don't change in this step.

The local databases keep answering list items until the model has proven itself.

A list item doesn't keep its record. It keeps only its library identity: its reference, its source and its variant data. When Kodi needs more data about an item, it asks the library for it by the reference.

## Building blocks of the model

Each building block has a table of its properties in the [model reference](#model-reference) at the end of this document.

| Building block | What it is |
|---|---|
| **[Reference](#reference)** | Which item, collection or person something is. Every node has one. |
| **[Record](#record)** | The data of a node, whatever kind of node it is. |
| **Media item** | Something you watch or listen to: a movie, an episode, a music video, a song, a picture, … Its data is a record. If it has variants, it holds them: its progress and its source are on the variants. |
| **[Variant](#variant)** | One form of a media item: an edition, a quality, or the same item in another format. Every variant is a complete item of its own, held by its item. |
| **[Source](#source)** | Where a variant is played from. A source has nothing of its own to show. Several sources of one variant are interchangeable copies, not pieces of it. |
| **Collection** | A node that holds other nodes: a set, a TV show, a season, an album, an extras folder. Its data is a record; its children are linked to it by [child links](#link), possibly of several types (a set holding movies and TV shows). |
| **[Category](#category)** | A typed value that items carry and that the user can browse by: a genre, a studio, a country, a mood, a platform, … |
| **Tag** | A free label on items, usually set by the user. It is only its text, by which it is identified and merged. |
| **[Person](#person)** | Anyone credited on items: an actor, a director, a composer, the artist of a song or an album (also a band or an orchestra), … |
| **[Link](#link)** | A relation between two nodes, of one of four kinds: child, variant, related or person (see the next section). |

An **extra** isn't a building block of its own. It is a node that is linked to its item by a **related** link of an owned type: `trailer`, or the generic `extra`. Extras are nodes of one of two item types, whatever their media:

- `extra` is a playable extra, such as a trailer, a commentary or a poster scan. Kodi tells audio, video and pictures apart by the MIME type of the source.
- `extrafolder` holds extras and further extras folders, such as "Behind the scenes" or an artbook.

## Relations between nodes

| Relation | Between | Carries | Example |
|---|---|---|---|
| **child** (browse) | a container and an item | the position (track, episode, order in a collection) | show → season → episode, album → song, set → movies |
| **variant** | items of the same media type, one level deep | nothing; the variant node holds its own labels (edition, release, …), and its quality follows from its streams | the theatrical cut and the director's cut of a movie; 4K and 1080p side by side; a song as FLAC and as MP3 |
| **related** | any type and any type | a declared related type (sequel, soundtrack, trailer, …) and a position | Star Trek TNG and its movies; a movie and its soundtrack album; a movie and its trailers and featurettes (extras) |
| **person** | a person and an item | the role (actor, director, composer, …); one link per role | an actor who also directed the film |

Below a variant, **sources** tell where it is played from: a file, a stream, a disc playlist. Sources have nothing of their own to show.

- A backend describes the one copy it plays for each item or variant. Copies that a user tells apart are variants. Different ways of delivering one copy are playback options.
- A variant has several sources only when Kodi folds duplicates: the same content exists locally and on a server, or on two servers. Kodi then builds one source per member, each with its owner, and picks one when playback starts, by availability or by preference.
- **Every source has one or more parts.** A file, a disc or a stream is one part. The files or discs of a stack are the ordered parts of one source, all needed for one playback; they aren't several sources.
- **A locator says which section of a part an item is**, when the item isn't the whole part. It is a start and an end time (an episode in a file that holds several episodes, a song in an audio file split by a CUE sheet), or an index, the number of a section the part itself counts (a playlist of a Blu-ray, a title of a DVD), or both: two episodes in one playlist of a Blu-ray have the same index and different times, which count from the start of the playlist. Several items can share one source with different locators. In a stack, each part has its own locator, such as a stack of Blu-ray discs that plays another playlist on each disc.
- The locator belongs to the item, not to the way the source is delivered. So it comes with the source description in the listing, and not with the playback options that resolving a part returns. Kodi gives it to the player together with the playback option it plays.
- The player plays only the section. As for a track of a CUE sheet, playback starts at the start and stops at the end, and the time shown, seeking and the item's progress are within the section: a resume point of an episode is counted from the episode's start, not from the file's.
- For an item with a locator, Kodi prefers a player that can play the section. If the player used can't, such as an external player or a UPnP renderer, it plays the whole part as it does today, and Kodi saves no progress for the item: that progress would be the part's, not the item's, and would be wrong for the backend.

```mermaid
flowchart TB
  SET["set: Star Trek Collection"]
  TNG["tvshow: Star Trek: TNG"]
  S1["season 1"]
  E1["episode 1×01"]
  FC["movie: First Contact<br/>(default variant: Theatrical)"]
  INS["movie: Insurrection"]
  V1["variant movie<br/>edition: Theatrical · 1080p"]
  V2["variant movie<br/>edition: Director's Cut – Remastered · 4K"]
  V3["variant movie<br/>edition: Director's Cut – Remastered · 1080p"]
  SRC1["source: file.mkv"]
  SRC2["source: disc.iso, playlist 00012"]
  EX["extrafolder: Behind the scenes"]
  P["person: Jonathan Frakes"]
  ALB["album: First Contact (soundtrack)"]

  SET -- child --> FC
  SET -- child --> INS
  TNG -- child --> S1 -- child --> E1
  TNG <-- related --> FC
  TNG <-- related --> INS
  FC -- variant --> V1
  FC -- variant --> V2
  FC -- variant --> V3
  V1 -. source .-> SRC1
  V2 -. source .-> SRC2
  FC -- "related: extra (owned)" --> EX
  P -- "person: actor" --> FC
  P -- "person: director" --> FC
  FC <-- "related: soundtrack" --> ALB
```

**Rules**

- **Variant or separate item?** If two items have the same identity in the external system the backend follows, they are variants. A director's cut or a remaster of a movie has the same IMDb or TMDB id, and a remastered song keeps its MusicBrainz recording id. If they have different identities, they are separate items, linked through **related** if at all. A live recording, for example, has its own recording id and is on its own album. The backend decides; the model allows both.
- **An item with variants holds complete items.** The variants of a movie are movies, each with its own reference and its own identity path, like any other movie. A variant carries all of its data, because versions can differ in more than art, runtime and streams: a special edition released five years after the theatrical cut has its own release date, and a cut with added scenes can have another content rating. The **labels** belong to the variant. Quality isn't a label; it follows from the stream details.
- **A variant that names its item can leave out what it shares with it.** If a backend doesn't send a value for such a variant, such as its plot or its cast, Kodi shows its item's: from the same answer when the item is in it, otherwise by asking for the item. This holds for listings and for a variant asked for on its own. A variant that doesn't name its item must be complete. Whether a backend sends complete variants, which saves Kodi asking for the item, or only what differs, is up to the backend. This is a fallback, not a rule that variants inherit.
- **An item with variants can have data of its own.** Whether that makes sense depends on the media type:
  - An album as a work (a MusicBrainz release group) has its own title, artist and first release year, and its editions (standard, deluxe, remaster) are its variants, each with its own songs.
  - A movie shows the data of its default variant.
- **An item with a default variant behaves like that variant;** it plays it and shows its data. An item with variants but no default behaves like a set: it opens as the list of its variants.
- **An item with variants has an id that stays when its default variant changes.** A backend whose item and default variant share one id uses that id. A backend without an id for such an item lists the variants as items of their own.
- **A variant's id resolves on its own.** Its backend finds it by its id alone; a backend whose server has no such id builds one, such as from the item's id and its own id for the variant. The id should stay the same when the variant is split off into an item of its own or an item is merged in as a variant, so that favourites and progress keep working; where a backend can't keep it, they are lost for that variant.
- **Kodi addresses an edit to the node it was made on.** An edit on a variant, such as its user rating, title or sort title, is sent for that variant; an edit on an item is sent for the item. The backend decides where it keeps the value: per variant, or once for the whole item if that is all it stores. It then reports every node whose value changed, so Kodi updates each of them. A backend that can't edit a single variant says so through the capability for that variant.
- **Variant labels have types, declared per content type.** A variant uses labels to tell what Kodi can't see in its streams. The label types are declared by its content type:
  - movies, TV shows and music videos: an `edition` (theatrical, director's cut, extended) and a `release` (Blu-ray rip, remux, WEB-DL, TV recording);
  - music: an `edition` (deluxe, remaster) and a `release` (CD, vinyl, web);
  - a custom content type declares its own, such as a `region` and a `revision` for games, or a `format` and a `translation` for books.

  Labels are free text. A label of a type that its content type doesn't declare is left out. What differs in the streams (resolution, HDR, 3D, languages, codecs) stays in the stream details, which are the same for every backend.

  Skins show the labels joined in their declared order with `ListItem.VariantName`, for any type, along with `ListItem.HasRelations(variants)` and `ListItem.IsDefaultVariant`. Later, custom types get a label by type (`ListItem.VariantLabel(region)`). The video labels that skins use today (`ListItem.VideoVersionName`, `HasVideoVersions`, `IsDefaultVideoVersionName`) stay, and for the versions of the local library the generic labels fall back to them.
- **Variants are one level deep.** Variants have no variants of their own; two qualities of one edition are siblings. An item can have a default variant, as every movie with versions in the local database has.
- **Relations are generic, not per media type.** A movie with a variant is what skins know as `videoversion`. A song with a variant, or a picture with a variant (RAW and JPEG), needs no new kind of relation. Existing types such as `VIDEO_VERSION` stay as mappings at the boundary, just as `ACTOR`, `DIRECTOR` and `WRITER` map to a person link with a role.
- **Variant or source?** If the user sees and chooses it, and it has its own metadata, it is a variant. If it is a technical detail with nothing to show, it is a source: a disc playlist, the parts of a stack, the episodes of a file that holds several. Several episodes can share one source with different locators, such as one Blu-ray ISO. Copies that differ in something the user cares about (edition, quality) are variants; identical copies are sources of one variant.
- **Related types are declared** centrally, like category types, and they tell Kodi how to treat a link.
  - An `owned` related type makes the related node an extra of the item. The extra is reached through the item and isn't listed in the library on its own. "Owned" says nothing about storage: a service can add owned links to an item of another backend.
  - The target of an owned link is an `extra` or an `extrafolder`, and the target of any other link is not. Kodi leaves out an answer where the two don't match.
  - `extra` is the generic owned type, for an extra that no more specific type fits.
- **A link is named from the item it is asked for.** When Kodi asks for the related items of Insurrection, a provider answers First Contact as its `prequel`. That holds whether the provider stores the link from that side, stores it from the other side as a `sequel`, or doesn't store it at all. How a provider stores links is its own business; Kodi shows the type it is given.
- **Nested extras come from the target, not from the relation.** An owned link can point to an `extrafolder`. The children of that folder are ordinary child links, and they can be folders again. The contents are reached only through the folder, which is not a child of any library node.
- **Collections can be mixed and ordered.** A set holds its members as children, possibly of several types (the collections of media servers hold movies and TV shows), and the membership link carries an order. A collection is a container, whereas **related** is a link between peers.
- **Editing a relation** is the job of the backend or service that holds it.

**Related types and extras: examples**

Related types as Kodi might declare them. The labels are strings of the declaring add-on:

```xml
<related type="sequel" label="…"/>
<related type="prequel" label="…"/>
<related type="soundtrack" label="…"/>
<related type="soundtrackof" label="…"/>
<related type="spinoff" label="…"/>
<related type="spunofffrom" label="…"/>
<related type="trailer" label="20410" owned="true"/>
<related type="extra" label="…" owned="true"/>
```

| Link | Type | Owned | Asked for the other item, a provider answers |
|---|---|---|---|
| First Contact → Insurrection | `sequel` | no | Insurrection → First Contact, `prequel` |
| First Contact → its soundtrack album | `soundtrack` | no | the album → the movie, `soundtrackof` |
| TNG → Deep Space Nine | `spinoff` | no | Deep Space Nine → TNG, `spunofffrom` |
| First Contact → its theatrical trailer | `trailer` | yes | nothing: an extra is reached only through its item |
| First Contact → "Behind the scenes" | `extra` | yes | nothing |

Extras are `extra` or `extrafolder` nodes, whatever their media. The MIME type of the source tells Kodi how to play them:

| Extra | Item type | Source MIME type | What Kodi does |
|---|---|---|---|
| a trailer | `extra` | `video/mp4` | plays it |
| a commentary or an interview | `extra` | `audio/flac` | plays it |
| a poster scan | `extra` | `image/jpeg` | shows it in the picture viewer |
| an artbook as images | `extrafolder` with an `extra` per page | `image/jpeg` | opens the folder; playing it starts a slideshow |
| the soundtrack of a game | `extrafolder` with an `extra` per track | `audio/…` | plays it like an album |

Nested extras: an owned link points to a folder, whose children are ordinary child links.

```
movie ──related (extra, owned)──────▶ "Behind the scenes" (extrafolder)
                                          ├─child─▶ "Making of" (extra)
                                          └─child─▶ "Visual effects" (extrafolder)
                                                       └─child─▶ "Space battle breakdown" (extra)
```

**Example: works, recordings and releases**

Music and literature often describe their content in layers. A **work** is a piece of authorship, such as a composition, its lyrics, a book or a screenplay. A work is **performed**, a performance is **recorded**, and recordings are **released**. Releases are grouped into albums, box sets or seasons. A work can be **part of** another work, such as a movement of a symphony or a chapter of a book, and a work can be **derived** from another, such as an arrangement or the screenplay of a novel. A movie combines several works: a screenplay that may be based on a book, a soundtrack of recordings of musical works, and its own photography.

The model expresses these layers with its existing building blocks. It doesn't need a separate concept for works:

| Layer or relation | In the model | Example |
|---|---|---|
| work | a node of a type `work`, which isn't playable, like a set | Beethoven's Symphony No. 9; the novel "Solaris" |
| part of a work | a holder, with the position below it | the 4th movement of the symphony |
| derived work | a related link of a declared type, such as `arrangementof` or `basedon` | a piano arrangement of the symphony; the film "Solaris" `basedon` the novel |
| recording or performance | the playable node Kodi has today (a song, a movie), with its performers as person links in their roles | a 1962 recording, with its conductor and orchestra |
| recording of a work | a related link of a declared type, such as `recordingof`; many to many, as a medley records several works and a work has many recordings | the 1962 recording `recordingof` the 4th movement |
| release | an album, with its editions as variants labelled by `release` | the CD and the vinyl release of the album |
| grouping of releases | holders, with the disc as the group of a track's position | a box set holding the album; the track on disc 2 |

```
work: Symphony No. 9 ──child──▶ work: 4th movement
                                        ▲
                                        │ related (recordingof)
                                        │
box set ──child──▶ album ──child──▶ song: 4th movement (recording, 1962)
                                        ▲
                                        └── person: conductor, orchestra
```

Works are optional. Most backends know only recordings and releases, so the model doesn't require the layers above them. A backend that knows works, for example from MusicBrainz work ids, gives them as nodes of the type `work`, with their parts as holders and their recordings as related links. Kodi's own type `work` and the related types `recordingof`, `arrangementof` and `basedon` would be declared when a backend gives works. Works also help when folding duplicates: two recordings of the same work from different backends are related through the work's external id, without being folded into one item, because they are different recordings.

**Resolving relations**

The far end of a relation (a variant, an extra, a related item, a member of a collection, a person) can be named in two ways. Whoever can resolve it answers:

| Target named by | Resolved by | Example |
|---|---|---|
| an **internal reference** `{backend instance, type, id}` | the backend that owns the id | a media server linking a TV show to a movie by its own item id; the link between a movie and a TV show in the local database; Jellyfin's media sources as variants |
| **external ids** (IMDb, TMDB, TVDB, MusicBrainz, a TMDB collection id, …) | any backend, provider or service that knows items with those ids | the movies of TNG, found in the local library and on a server by their TMDB ids; an extras service listing trailers for a TMDB id; "the 4K copy on server B" as a variant; the members of a collection, by a TMDB collection id |

- **A provider doesn't have to own the node it adds to.** A backend answers for its own items. It can also offer its items as variants, extras or related items of a node of another backend, matched by external ids. A service owns no browsable library at all and only answers lookups of relations (extras, trailers, related media).
- **Kodi asks every provider that can answer for the node's type, and merges the results.** Every result carries its own reference, so opening it, playing it and editing it reach its owner. `ListItem.Backend*` shows where it comes from.
- **The same match by external ids folds duplicates in phase 6 (library model)**, so it is built only once. A folded node belongs to Kodi and consists of members, one per backend. What goes to which member is described in [Paths](paths.md#three-kinds-of-paths). Episode orders (aired, DVD, …) aren't variants: they are alternative arrangements of the same episodes, chosen per show (described in the same place).
- **Targets that nobody can resolve**, such as a related movie that is in no library or a server that is offline, are left out. Where it is useful, they are shown as unavailable instead, for example "missing from the collection".
- **Cost:** resolving by external ids may ask several providers. So it happens lazily, in the info dialog or when playback starts, and the results are cached. Listings carry at most a hint that relations exist.

**Loading relations lazily**

Asking several backends and services about every listed item would make every listing as slow as the slowest provider. So:

- **Listings carry hints only:** the "has links" of each record, which tell whether it has variants, extras or related items, and how many if the backend knows. A related link of an owned type counts as an extra, any other as a related item. The local database already computes the first two for every row, and media servers usually send them with their listings (for example, a count of media sources). Providers that match by external ids contribute no hints.
- **The item's own variants can be asked for as a detail.** The backend of an item knows its variants when it gives the item, so a listing can ask for them as a detail, just like stream details or the cast. Kodi asks for them where it lists every variant instead of its item (flattened listings, `videolibrary.flattenversions`). Such listings show only the variants from the item's own backend. Everywhere else the listing carries the hint, and Kodi asks for the variants item by item: in the hybrid folder and in the info dialog, and, once relations exist, through the relation request to every provider.
- **Details are resolved on demand:** in the info dialog, when playback starts (the version chooser), or when a skin asks about an item that has no hint. The GUI evaluates only visible items, so resolving on demand is naturally limited to what is on screen. Info labels are evaluated on the GUI thread, so the first answer is the hint, or "unknown", which counts as false. A background job then resolves the item and refreshes it.
- **Results are cached** per item reference, and dropped when the item or its backend changes.
- **For skins this means** that relation flags from other providers may arrive a moment later. Flags from the item's own backend come with the listing.
- **Art and stream details** are detail sets ([browse model](browse-model.md#what-a-listed-item-carries)), so they load for the visible items, not for the whole listing up front, alike for every backend. A backend that has them for free includes them in its listings anyway.
- **Progress belongs to the variant**, not to its sources, just as the local database keeps the play state per file and media servers keep it per media source. This way the finish count and the current position survive switching between copies. The progress of an item with variants follows from them (see "Progress of an item with variants").

The add-on APIs speak the model before the binary API (phase 7) freezes them: backends answer in records, and edits name an item by its reference rather than by a GUI item.

## Model reference

The properties of the building blocks. The tables don't prescribe a programming language: they describe what each class holds, for the Python API, the binary API and Kodi's own code alike. "Optional" means a backend may leave the property out.

### Reference

| Property | Value | Description |
|---|---|---|
| backend instance | text | `<provider>/<instance>`, such as `library.backend.mediaserver/srv-4f2a.anna` |
| type | media type | `movie`, `episode`, `person`, a custom `x-…` type, … |
| id | text | the backend's own id; unique within the instance only |
| external ids | map of id type to id, optional | such as `imdb: tt0117731`, `tmdb: 199`; also for people and collections (a TMDB collection id) |

### Record

The data of any node: a media item, a variant, a collection or a person. Which properties apply depends on the node's type (see "Common metadata by type").

In the answer to a listing of extras or related items, each record comes with its related [link](#link) to the listing's parent: its related type (the link's subtype) and its position. These belong to the link, not to the record: the same node can be the sequel of one node and the prequel of another. A listing of children needs nothing extra, because each child's position is on its holder link, which the record carries.

| Property | Value | Description |
|---|---|---|
| reference | [reference](#reference) | which node it is |
| holders | list of [links](#link) of the kind child | the links to the items holding it, each with the node's position below that item: the direct ones always, those further up optionally |
| title | text | also the label Kodi shows |
| sort title | text, optional | for a person, the sort name, such as "Spielberg, Steven" |
| original title | text, optional | |
| description | text, optional | a plot, a review, a biography, a caption |
| began | date, optional | premiered, first aired, released, born, formed, taken; may be partial (a year, or a year and month) |
| ended | date, optional | the end of a show, died, disbanded; may be partial |
| added | date and time, optional | when it was added to the library |
| duration | seconds, optional | |
| ratings | list of [rating](#rating), optional | |
| user rating | number from 1 to 10, optional | |
| content ratings | list of [content rating](#content-rating), optional | who it is suitable for, one per rating system |
| art | map of art type to image, optional | an image is a URL, or a path relative to the backend's server; the art of holders is prefixed with their type (`album.thumb`) |
| type metadata | the fields of the node's type | see "Type metadata"; for a custom type, the fields its type add-on declares |
| categories | list of [category](#category), optional | |
| tags | list of text, optional | |
| people | list of [links](#link) of the kind person, optional | who is credited on it, and in which role |
| variants | list of [variant](#variant) | when the listing asks for them as a detail |
| source | [source](#source), optional | the one copy the backend plays; for a playable item without variants |
| progress | [progress](#progress), optional | for a playable item without variants |
| has links | map of [link kind](#has-links) to [count](#count), optional | which other links it has, and how many if the backend knows; a kind that is missing means unknown |
| total | number, optional | of a value, such as a genre: the total of the listing it leads to |

### Rating

| Property | Value | Description |
|---|---|---|
| source | text | who rated: `imdb`, `tmdb`, `default`, … |
| value | number | |
| votes | number, optional | |
| default | yes or no | the rating Kodi shows |

### Content rating

| Property | Value | Description |
|---|---|---|
| value | text | as the rating system writes it: `PG-13`, `FSK 12`, `Explicit` |
| system | rating system, optional | the declared id of the rating system, such as `mpa`, `fsk`, `pegi` or `advisory`, if the backend knows it |
| region | country, optional | the ISO 3166-1 code of the country it applies to, only if the backend doesn't know the system |
| default | yes or no | the content rating Kodi shows when it can't pick the one for the user's region |

### Progress

| Property | Value | Description |
|---|---|---|
| finish count | number | how often the user finished the item |
| last used | date and time, optional | when the user last used it |
| current position | number, optional | where the user stands in it, in the unit of its type (seconds, pages, children) |
| length | number, optional | the length the current position was taken against, in the same unit |

### Count

| Property | Value | Description |
|---|---|---|
| total | number, optional | how many there are; missing if the backend only knows that there are some |
| finished | number, optional | how many of them the user finished |

### Has links

The keys of a record's "has links". They are one vocabulary for every type, so a new kind of relation needs no new property. Where a record holds its variants (asked for as a detail), they also mean that it has variants.

| Key | Counts | Example |
|---|---|---|
| `variant` | its variant links | the editions of a movie |
| `extra` | its related links of an owned type | the trailers and featurettes of a movie |
| `related` | its related links of any other type | the sequel of a movie |
| `child` | its child links | the seasons of a show |
| `item` | the playable nodes anywhere below it, through child links | the episodes of a show |

A count with a total of 0 means none. Skins keep their labels (`ListItem.HasRelations(variants)`, `TotalEpisodes`, `WatchedEpisodes`, …), which Kodi fills from the counts.

### Variant

A variant is a complete [record](#record) of its item's type, with its own reference. Values a backend leaves out are shown from its item (see the rules above). In addition it has:

| Property | Value | Description |
|---|---|---|
| labels | map of label type to text | for what its streams don't tell, such as `edition: Director's Cut`; the types its content type declares |
| default | yes or no | whether it is the variant its item plays |
| stream details | video, audio and subtitle streams, optional | they tell its quality |
| item | [reference](#reference), optional | the item that holds it, when the backend knows it; Kodi also knows it from a listing of the item's variants |

#### Progress of an item with variants

Variants can be different editions, such as the theatrical cut and the director's cut, or copies of the same edition, such as a 4K and an HD copy. Watching one copy of an edition means having watched that edition, but not the other editions. So for its progress, an item groups its variants by their edition label: variants with the same edition are one edition, and variants without an edition label are one edition together. A content type that declares no edition label has a single edition.

An item shows the progress of its variants as one:

- **Finished** when every edition is finished. An edition is finished when any of its variants is.
- **Partly finished** when some editions are finished but not all. Kodi shows this as it shows a set of which some movies are finished: with the number of editions and of those finished.
- **In progress** when a variant is in progress; that variant is the one that resumes. If several are, the one played last is shown.
- **Last played** is the latest of its variants; the **finish count** is the total of its variants.
- **Marking the item** as finished or not finished marks every variant, as marking a set marks every movie in it. Each variant can be marked on its own in the list of the item's variants.

The grouping only decides the item's progress. The list of an item's variants stays one list, and each variant in it shows its own progress.

"Finished" applies to every media type. For video, music and audiobooks, Kodi tells it from playback. For games it comes from the user marking it, or from a backend or game client that reports it, such as through a save state or achievements.

What Kodi plays when the item is played is in [Playback](playback-and-listings.md#playing-an-item-with-variants).

### Source

| Property | Value | Description |
|---|---|---|
| owner | backend instance | the backend that resolves it |
| kind | file, disc image, disc folder or stream | |
| MIME type | text, optional | tells Kodi the player before it resolves the source |
| container | text, optional | |
| parts | ordered list of [parts](#part), at least one | one for a file, a disc or a stream; several for a stack, all needed for one playback |

The add-on APIs may also take a URL or an id and a locator directly on the source, as a source with one part.

### Part

| Property | Value | Description |
|---|---|---|
| URL | text | of a local part: the listing gives it |
| id | text | of a remote part: the owner's id, which resolving names when playback starts (see [Playback paths](playback-and-listings.md#kodi-builds-the-path-the-backend-resolves-the-source)) |
| locator | [locator](#locator), optional | which section of the part the item is, when it isn't the whole part |

A part has a URL or an id.

### Locator

| Property | Value | Description |
|---|---|---|
| start, end | time, optional | the section of a file the item is, such as one episode of a file that holds several, or a song of a file split by a CUE sheet; with an index, counted from the start of the indexed section |
| index | number, optional | the number of the section the item is, as the part counts its sections: a playlist of a Blu-ray, a title of a DVD, each in an image or a folder |

### Category

| Property | Value | Description |
|---|---|---|
| type | category type | declared once, such as `genre` (see [browse model](browse-model.md#categories-and-tags)) |
| value | text | the value as the backend has it, never translated |
| id | text, optional | the backend's id, if it keeps values as items of their own |
| external ids | map of id type to id, optional | such as `tmdb: 878` |
| art | map of art type to image, optional | such as the logo of a studio |
| total | number, optional | of a listed value: the total of the listing it leads to |

A category can be identified by something other than its text, such as an external id, even where a backend doesn't give one. Values from several backends are merged by an external id they share, otherwise by type and text.

### Person

A person is a [record](#record) of the type `person`. Its title is its name, its sort title its sort name, its description its biography, and `began` and `ended` its dates of birth and death, or of forming and disbanding. Its type metadata is its gender, its kind (person, group, orchestra, …), a disambiguation and its instruments.

Without a shared external id, people are merged by name and date of birth. Roles aren't properties of the person: they are on the [link](#link) to each item, one link per role. The local databases keep video people and music artists apart, so they are two sets of persons until they are merged by external id.

### Link

A link is a relation between two nodes. Its kind says what the relation is, and the other properties depend on the kind.

| Property | Value | Description |
|---|---|---|
| kind | child, variant, related or person | |
| subtype | text, optional | the declared vocabulary of the kind: the role of a person link (`actor`, `director`, `artist`, …, see [browse model](browse-model.md#people); one link per role), the related type of a related link (`sequel`, `soundtrack`, `trailer`, …, named from the node it is asked for) |
| from | [reference](#reference) | the collection (child), the item (variant, related), the person (person) |
| to | [reference](#reference) | what it holds (child), the variant (variant), the related node (related), the item the person is credited on (person) |
| title, thumb | text and image, optional | of the node at the other end, so Kodi can show it without asking for it: the title of a holder, the name and thumb of a person |
| label | text, optional | the link's own text, which belongs to neither node: for an actor, the character they play |
| position | [position](#position), optional | the order of children (the episode, the track, the order in a set), of extras, and of the cast |

Links travel in one of three ways, by how many of them a node has and how often Kodi needs them:

- **In the record:** links that are few and always needed. These are the people credited on a node, and its holders, which are its child links seen from the child, with its position below each holder.
- **With each node of a listing of extras or related items:** each listed record comes with its related link to the node the listing is of, with the related type and the position. A related node doesn't name the nodes it is related to, so this link can't be in its record.
- **With each node of a listing between people and items:** each listed person of an item, and each listed item of a person, comes with its person link, in a requested role or in any. It carries the role, and where they apply, the link's label, such as the character an actor plays, and its position, such as the order of the cast. The cast of a movie needs each actor's character, and a filmography each movie's, even when the role was asked for. Someone credited in several roles on one item, such as a composer who also conducts, is listed once per link.

A record can also say how many of something it has without listing them: how many variants, extras or related items a movie has, or how many seasons and episodes a TV show has and how many of them are finished. Kodi uses these numbers to show counts and to decide what to offer, such as an "Extras" button. The items themselves come from a listing when Kodi needs them. These numbers are hints, the record's [has links](#has-links) properties. They carry no actual links.

### Position

| Property | Value | Description |
|---|---|---|
| number | number | the episode number, the track number, the order in a set, the number of a season, the order of an extra or in the cast |
| group | number, optional | the season of an episode or the disc of a track, so that the node shows both numbers with only its direct holder |
