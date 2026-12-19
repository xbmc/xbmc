# Library backends

A library backend is anything Kodi asks for library content: the local databases, an add-on that talks to a media server, or a client built into Kodi (UPnP). Kodi asks a backend for listings and for single items, and sends it the changes the user makes. Kodi's windows, dialogs and skins never talk to a backend directly: they go through the library manager, which knows every backend.

This file describes what a backend is, how an add-on declares one, what it can declare it supports, and the calls every backend answers. What the calls carry is described in the other topic files, which this one links to.

## Providers and instances

### Provider and instance

A backend is a **provider** plus an **instance** of it, identified as `<provider>/<instance>`. The provider is the code: the add-on (e.g. `library.backend.mediaserver`) or a built-in id (`database`, `upnp`). The instance is one configured server. One provider can run several instances, for example two remote Kodi servers, or two users on the same media server.

Examples of backend ids:

| Backend id | What it is |
|---|---|
| `database/video` | the local video database |
| `database/music` | the local music database |
| `library.backend.mediaserver/srv-4f2a.anna` | user Anna on one media server, through an add-on |
| `upnp/uuid-1234-abcd` | a UPnP server, by its UUID (built in, later) |

### The id a backend declares

The instance part is an id the backend declares for what it connects to, for example the server's own id plus the user, or a UPnP server's UUID. Without one, Kodi falls back to the add-on instance id.

The declared id keeps favourites, custom nodes and smart playlists working when a user deletes an instance and sets it up again for the same server. An add-on instance id would change in that case (PVR has this problem today). Kodi stores the declared id, so paths also resolve while a server is offline.

Rules for declared ids:

- unique per instance: two users on one server need two ids;
- path-safe: only `[a-z0-9._-]`;
- never purely numeric.

The display name comes from the instance's settings.

### The local library is two instances

The local library is two instances of the `database` provider, `database/video` and `database/music`. They are two databases with their own schema, settings, scans and availability: a MySQL music database can be down while the video one is up.

Code that isn't moved over to backends yet (JSON-RPC, the `VideoLibrary` / `AudioLibrary` events) can tell the two apart by the id. A single instance for both would work too (a prototype did that), but those places would then have to work out the database from each item's type, with exceptions such as music videos, which live in the video database.

How the local databases become a backend like the others is described in [The local database as a self-contained backend](local-database-backend.md).

## Declaring a backend add-on

A backend add-on declares itself in its `addon.xml`. Everything Kodi needs to know before it calls the backend is declared there: the content types it can serve and what it supports. Kodi reads this without starting the add-on.

```xml
<addon id="library.backend.mediaserver" name="Media server" version="1.0.0" provider-name="…">
  <requires>
    <import addon="xbmc.python" version="3.0.0"/>
    <!-- shared type add-ons, for custom content types other backends serve too -->
    <import addon="library.type.homevideos" version="1.0.0"/>
    <import addon="library.type.books" version="1.0.0"/>
  </requires>

  <!-- the backend: what it can serve and what it supports -->
  <extension point="kodi.library.backend"
             content="movies tvshows music x-homevideos x-audiobooks x-podcasts">
    <capability type="playstate"/>
    <capability type="userrating"/>
    <capability type="chooseart" upload="true"/>
    <capability type="refresh"/>
  </extension>

  <!-- a custom content type no shared type add-on declares yet, declared here -->
  <extension point="kodi.library.types">
    <contenttype id="x-podcasts" group="audio" label="30210">
      <itemtype id="x-podcast">
        <holds type="x-podcastepisode" shows="playstate"/>
      </itemtype>
      <itemtype id="x-podcastepisode"/>
    </contenttype>
  </extension>

  <!-- the script that registers the backend and answers Kodi's calls -->
  <extension point="xbmc.service" library="service.py"/>

  <!-- an action of this server, offered on its items only -->
  <extension point="kodi.context.item">
    <menu id="kodi.core.main">
      <item library="addtocollection.py">
        <label>30200</label>
        <visible>String.IsEqual(ListItem.BackendProvider,library.backend.mediaserver)</visible>
      </item>
    </menu>
  </extension>

  <extension point="xbmc.addon.metadata">…</extension>
</addon>
```

### Content types

`content` lists the content types the add-on *can* serve: Kodi's own (`movies`, `tvshows`, `musicvideos`, `music`) and custom ones (`x-…`). A custom content type comes from a type add-on the backend imports, shared with other backends so they mean the same content, or from a `kodi.library.types` extension in the backend's own `addon.xml`; both are declared the same way ([Type declarations and custom types](browse-model.md#type-declarations-and-custom-types)). What an instance actually *has* is learned at runtime: Kodi asks when the instance connects and keeps it current through change notifications. A server with only a movies library shows no TV show nodes. Kodi never asks a backend for a content type it doesn't serve or doesn't have. Content types, media groups and type add-ons are described in [Browse model and identity](browse-model.md#content-types).

### The service

The backend itself is an object in the add-on's service script. The script registers it with Kodi and then waits for Kodi's calls; the backend stays resident while Kodi runs, so its connection, token, caches and websocket live in one process (see [How calls run](performance.md#how-calls-run)). The Python interface is shown below.

### Context menu entries

Actions that belong to one server (e.g. "add to the server's collection") are no part of the backend interface. The add-on declares them as context menu entries (`kodi.context.item`) with a condition on the item's backend, as in the example. The entries for a backend instance itself (in `media://backends/` and the `backends` library node) carry the instance's id too, so an add-on can offer instance actions there, such as wake-on-LAN.

A context menu script that needs to pass something to its running backend uses what Kodi already offers: a `JSONRPC.NotifyAll` message that the backend's `xbmc.Monitor` receives, or a changed setting. A direct way to call the backend and get a reply, through `kodilibrary`, can be added once backend add-on authors ask for it.

### Settings and discovery

Each instance has its own settings (server address, user), using the add-on instance settings that only PVR clients use so far. Python add-ons need a small API extension for them; until then a Python backend has just one instance. An optional discovery descriptor lets Kodi find servers in the network and offer the matching add-on ([roadmap](roadmap.md), phase 8).

## Capabilities

A capability is something the user can do with an item: mark it watched, rate it, choose its art. Kodi offers a capability for a backend item only if the backend declared it, and never offers anything else. Dialogs, context menus and skins all ask the same place (`ListItem.Can(…)` for skins), whatever backend an item comes from.

### Declared per add-on

| Capability | What Kodi offers | How it is stored |
|---|---|---|
| `playstate` | watched marks, "Mark as watched / unwatched", resume for items that play, the play state saved after playback | update call: play count, last played, resume point |
| `userrating` | "Set my rating", the rating while playing | update call: user rating |
| `chooseart` | the art dialog | art calls to list the choices, update call to store the chosen image |
| `editdetails` | editing the title and the sort title | update call: title, sort title |
| `refresh` | "Refresh" in the info dialogs | refresh call |
| `delete` | "Remove from library" | remove call |

A declaration covers every item of the backend. Where Kodi offers a capability is not the backend's concern: see [How Kodi answers](#how-kodi-answers).

`chooseart` has two attributes, both off unless set:

- `upload="true"`: the backend can store an image file the user picks from Kodi's sources and drives, so the art dialog offers "Browse". The backend reads the file through Kodi's file system and uploads it.
- `addarttype="true"`: the backend stores art types the user names, so the art dialog offers "Add art type".

Kodi has more capabilities (sets, tags, versions, extras, linking a TV show, scanning). They are answered for the local databases only, until they move to backends in their own steps ([roadmap](roadmap.md), phase 5).

### Narrowed per item

A listed item may narrow what the add-on declared, for example an item the user may mark watched but not rate:

```python
item = kodilibrary.Item("4711", "movie")
item.setCapabilities(["playstate"])
```

Without such a list, everything the add-on declared applies to the item. An item can only narrow, never add a capability the add-on didn't declare. A backend narrows where its server can't do something for an item, for example genres it can't rename or remove.

### How Kodi answers

Kodi answers "can this item do X" from what it already has, without calling the backend's server. Three layers answer in turn, each for what it owns, and an item can do X only if all three agree:

1. **The GUI:** whether Kodi's windows, dialogs and menus offer X for such an item. This is the same for every backend, the local library included, and it is checked first, because it is the cheapest check. Dialogs, menus and skins ask this layer (`ListItem.Can(…)` for skins). The actions behind the entries are the same for every item type, such as a rating or a title sent to the item's backend; what depends on the type is where an entry is offered, for example "Edit sort title" for movies, TV shows and sets, or "Refresh" in the music info dialog but not in the song info dialog. Today each window, dialog and menu decides that by its own context. The goal is one place for these conditions, so that every window offering a capability applies the same ones; that is a step of its own.
2. **The library manager:** the library's rules, the same for every backend:
   - the profile's write lock: a locked profile can't change anything;
   - a change of the item still waiting for its backend: not again until it is stored;
   - what follows from the library model: the versions of an item that has variants; no write to a value merged by name across backends, such as a genre of the combined listing, which has no one backend to store it.

   Every write goes through the library manager, which refuses what this layer and the backend don't allow, whoever asks: dialogs, JSON-RPC, jobs.
3. **The backend:** its own domain only: what it declared in `addon.xml`, narrowed by the item's own list if it came with one, and what its items can do by themselves, such as resuming only items that play. A backend has no rules by item type for what the GUI does.

The GUI layer may ask the layers below it, never the other way round: the library manager and the backends don't depend on the GUI.

Skins ask this while drawing every visible item, so it has to be fast, and the GUI thread never waits for a backend.

### Locks and parental controls

A backend serves its content already filtered by its server for the user it logs in as; parental controls are the server's. Kodi adds no lock of its own: media source locks work by path and don't apply to backend items. Add-on settings are kept per profile, so each Kodi profile can log in as its own server user.

### Stored or not

A declared capability means the backend stores what it changes. A backend that doesn't declare `playstate` has no play state: Kodi ignores what it lists for it and keeps none itself, and its items offer no watched marks or resume. Kodi keeping such state for backends is a possible follow-up ([Playback paths and special listings](playback-and-listings.md#future-addition-item-state-kodi-keeps-for-backends)).

### The write has the last word

A backend may still refuse a write it declared, for example an item that became read-only on the server. A refusal is reported to the user like a failure, and the item stays as it was.

## The interface

Every backend answers the same calls, whatever it is built with: the local databases and built-in clients in C++ (`ILibraryBackend`), add-ons in Python (`kodilibrary.Backend`), and binary add-ons later ([roadmap](roadmap.md), phase 7), designed from the proven Python interface.

### The calls

| Call | Required | When Kodi calls it | Enabled by |
|---|---|---|---|
| **list** | yes | every listing: the children of a node (or, when recursive, the nodes of a kind anywhere within it), narrowed by a query, sorted and paged; also several items by their ids | |
| **get item** | yes | wherever exactly one item is needed: an item that changed, the node a listing is about (which names it), the item an info dialog shows | |
| **content types** | yes | what it can serve; for add-ons this comes from `addon.xml` | |
| **has content** | no | what it has, asked when it connects and after items were added or removed; drives `Library.HasContent()` and hides empty content types | |
| **is available** | no | before calling it: an unavailable backend stays listed, marked, and requests to it fail at once | |
| **update** | no | a change the user made: play state, user rating, chosen art, title, sort title | `playstate`, `userrating`, `chooseart`, `editdetails` |
| **art types**, **art choices** | no | the art dialog: the art types of an item, then the images and folders to choose from | `chooseart` |
| **refresh** | no | "Refresh": look up the item's information again | `refresh` |
| **remove** | no | "Remove from library"; what happens to the files is the backend's decision | `delete` |
| **resolve source** | yes, for remote backends | when playback starts: the URL and headers of a source ([Playback paths](playback-and-listings.md#stable-item-paths-sources-resolved-at-play-time)) | phase 6 |
| **art access** | no | once per session, for art given relative to the server ([Artwork](playback-and-listings.md#artwork)) | later |

In the other direction, the backend **reports changes** to Kodi (see below).

What a listing request carries and what a listed item carries is described in [Browse model and identity](browse-model.md). A listing also answers with its total where the backend knows it, and values with theirs where Kodi asks for them ([The total of a listing and of its values](browse-model.md#the-total-of-a-listing-and-of-its-values)). A backend applies every rule of a query or refuses the whole request; it never ignores a rule it can't apply ([Special listings are queries](playback-and-listings.md#special-listings-are-queries)).

### C++: `ILibraryBackend`

Trimmed to the declarations; the comments say what each call is for.

```cpp
namespace KODI::LIBRARIES
{
struct ListRequest
{
  Kind kind;                          // what is listed: movies, genres, people as directors, ...
  MEDIA::MediaType of;                // the media type of the listed items
  std::optional<Node> parent;         // whose children are listed; none for the top level
  bool recursive;                     // the nodes of the kind anywhere within the parent
  const MEDIA::CLibraryQuery* query;  // narrows the listing; null for all items
  SortDescription sorting;            // the order and the page
  std::vector<std::string> ids;       // only these items; empty for any
  std::set<Detail> details;           // what the items carry beyond the base set
};

class ILibraryBackend
{
public:
  // Who it is
  virtual const std::string& GetId() const = 0;  // "<provider>/<instance>"
  virtual std::string GetName() const = 0;
  virtual std::string GetIcon() const;

  // What it serves and has
  virtual std::vector<std::string> GetContentTypes() const = 0;
  virtual std::optional<bool> HasContent(Content content);  // nullopt: can't tell
  virtual bool IsAvailable() const;

  // Reading (both required)
  virtual bool List(const ListRequest& request, CFileItemList& items);  // false: refused or failed
  virtual std::shared_ptr<CFileItem> GetItem(const MEDIA::ItemReference& reference,
                                             const std::set<Detail>& details) = 0;

  // Capabilities
  virtual bool Stores(MEDIA::Capability capability) const;
  virtual bool Can(const CFileItem& item, MEDIA::Capability capability) const;

  // Writing
  virtual bool UpdateItem(const MEDIA::ItemReference& reference, const ItemChanges& changes);
  virtual std::vector<std::string> GetArtTypes(const MEDIA::ItemReference& reference);
  virtual ArtOptions GetArtOptions(const MEDIA::ItemReference& reference,
                                   const std::string& artType) const;
  virtual bool GetArtChoices(const MEDIA::ItemReference& reference,
                             const std::string& artType,
                             const std::string& folder,
                             CFileItemList& choices);
  virtual bool RefreshItem(const MEDIA::ItemReference& reference);
  virtual bool RemoveItem(const MEDIA::ItemReference& reference);

  // Playing: where to play a source of an item from, asked when playback starts
  virtual std::vector<PlaybackOption> ResolveSource(const MEDIA::ItemReference& reference,
                                                    const std::string& sourceId);

  // How its server is reached, for the art it gives relative to the server
  virtual std::optional<Access> GetAccess();
};
} // namespace KODI::LIBRARIES
```

`ItemChanges` holds one optional field per thing that can change (play count, last played, resume point, user rating, the chosen image per art type, title, sort title); a field that is empty stays as it is. One call carries everything that changed on one item. Relational features (sets, tags, versions) get calls of their own when they move to backends.

A listing's total goes on the list `List()` fills, and a value's total on the value's item (`SetTotal()`); a backend that doesn't know one sets none.

A playable item comes with its source description (`MEDIA::ItemSource`: the backend's id of the source, its kind and its MIME type), and any item with the ids it has in external databases (`MEDIA::ExternalIds`). `ResolveSource()` answers with the ways the source can be played, in the order the backend prefers them; a `PlaybackOption` is the URL to play, the headers it needs and its play method (direct play unless the backend says otherwise), and none means the backend can't play the source. `Access` is a base URL, query parameters and headers, which Kodi keeps in memory only (see [Artwork](playback-and-listings.md#artwork)).

Items are `CFileItem`s for now. Once the [library model](library-model.md) is in place (phase 6), backends answer in model records, and a `CFileItem` is built only for showing an item.

### Python: `kodilibrary.Backend`

An add-on subclasses `kodilibrary.Backend` and overrides the calls it supports. What the C++ interface has as separate calls is partly declared in `addon.xml` instead: the content types, the capabilities and the art options.

```python
import kodilibrary

class Backend(kodilibrary.Backend):
    def list(self, request):                  # required
        if not server.supports(request.getQuery()):
            request.refuse()                  # applies every rule or none
            return
        movies, total = server.movies(request.getSort(), request.getStart(), request.getEnd())
        request.setTotal(total)               # the matches without the page, where it knows them
        for movie in movies:
            item = kodilibrary.Item(movie.id, "movie")
            item.setLabel(movie.title)
            item.setArt({"poster": f"Items/{movie.id}/Images/Primary?tag={movie.tag}"})
            item.setExternalIds({"imdb": movie.imdb, "tmdb": movie.tmdb})
            item.setSource(kodilibrary.Source(movie.sourceId, "file", "video/x-matroska"))
            item.getVideoInfoTag().setPlaycount(movie.playCount)
            request.addItem(item)

    def getItem(self, request):               # required
        movie = server.movie(request.getReference().getId(), request.getDetails())
        if movie:                             # without setItem(), it doesn't have the item
            request.setItem(make_item(movie))

    def resolveSource(self, request):         # when playback starts
        option = kodilibrary.PlaybackOption(server.streamUrl(request.getSourceId()))
        option.setHeaders({"Authorization": server.token})
        option.setPlayMethod("directplay")    # the default; or "directstream", "transcode"
        request.addPlaybackOption(option)     # one or more, the preferred first

    def describeAccess(self, request):        # for art relative to the server
        request.setBaseUrl(server.url)
        request.setHeaders({"Authorization": server.token})

    def update(self, reference, changes):     # playstate, userrating, chooseart, editdetails
        if changes.hasPlayCount():
            server.setPlayCount(reference.getId(), changes.getPlayCount())

    def listArtTypes(self, request): ...      # chooseart: request.addArtType("poster")
    def listArt(self, request): ...           # chooseart: request.addImage(url), addFolder(id, label)
    def refresh(self, reference): ...         # refresh
    def remove(self, reference): ...          # delete

backend = Backend()
if kodilibrary.register(backend, "srv-4f2a.anna"):   # the declared instance id
    backend.serve()                                  # answers Kodi's calls until Kodi stops
```

- A listing request lists the immediate children of its parent. `request.isRecursive()` asks for the nodes of its kind anywhere within the parent; a backend that can't answer that refuses it, and Kodi walks the levels itself.
- An exception in a call means it failed; a write that raises is not stored.
- Calls arrive one after another on the service's thread, so add-on code needs no locking.
- A listing gives its total with `request.setTotal()`, the number of items it matches without its page or limit. A value, such as a person or a genre, gives the total of the listing it leads to with `item.setTotal()` when `request.getDetails()` contains `"total"`, and only where the backend counts exactly that number.
- An item without a source can't be played. Kodi uses the first source of an item until items can have several (phase 6.4).
- After a new token or address, the add-on calls `notifyAccessChanged()`, and Kodi asks `describeAccess()` again when it next needs it.

Every class and method of the Python API is documented in [`LibraryBackend.h`](https://github.com/da-anda/xbmc/blob/feat/library-backends/xbmc/interfaces/legacy/LibraryBackend.h) and [`ModuleKodilibrary.h`](https://github.com/da-anda/xbmc/blob/feat/library-backends/xbmc/interfaces/legacy/ModuleKodilibrary.h) on the proof-of-concept branch.

### How calls run

Calls are synchronous: a backend answers on whatever thread asks, and Kodi never calls from the GUI thread. Kodi calls several backends in parallel for combined listings, stops waiting when the user cancels or leaves, and gives up on a backend after a deadline. Details in [How calls run](performance.md#how-calls-run).

## Reporting changes

Whoever stores a change reports it, once, whatever caused it: a write from Kodi, a change made in the server's own web interface, or a sync. Kodi doesn't poll.

```python
ref = kodilibrary.Reference("movie", "4711")
backend.notifyChanged([ref], ["playstate"])   # play state of one movie changed
backend.notifyChanged([ref])                  # anything may have changed
backend.notifyAdded([kodilibrary.Reference("episode", "981")])
backend.notifyRemoved([ref])
backend.notifyContentChanged("movies")        # many changes at once, e.g. after a scan
backend.notifyState(False)                    # the server went offline
```

The aspects in `notifyChanged()` are named as the capabilities. They are optional: they let Kodi end the busy state of just those aspects and reload less. What Kodi does with the reports is described in [Change notifications](playback-and-listings.md#change-notifications).
