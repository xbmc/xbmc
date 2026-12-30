# Library backends

A library backend is anything Kodi asks for library content: the local databases, an add-on that talks to a media server, or a client built into Kodi (UPnP). Kodi asks a backend for listings and for single items, and it sends the backend the changes the user makes. Kodi's windows, dialogs and skins never talk to a backend directly. They go through the library manager, which knows every backend.

This file describes what a backend is, how an add-on declares one, what a backend can declare that it supports, and the calls every backend answers. What the calls carry is described in the other topic files, which this one links to.

## Providers and instances

### Provider and instance

A backend is a **provider** plus an **instance** of it, and it is identified as `<provider>/<instance>`.

- The **provider** is the code: an add-on (such as `library.backend.mediaserver`) or a built-in id (`database`, `upnp`).
- The **instance** is one configured server. One provider can run several instances, for example two remote Kodi servers, or two users on the same media server.

Examples of backend ids:

| Backend id | What it is |
|---|---|
| `database/video` | the local video database |
| `database/music` | the local music database |
| `library.backend.mediaserver/srv-4f2a.anna` | the user Anna on one media server, through an add-on |
| `upnp/uuid-1234-abcd` | a UPnP server, by its UUID (built in, later) |

### The id a backend declares

The instance part of the id is declared by the backend, for whatever it connects to: for example the server's own id plus the user, or the UUID of a UPnP server. If a backend declares none, Kodi uses the add-on instance id instead.

The declared id keeps favourites, custom nodes and smart playlists working when a user deletes an instance and sets it up again for the same server. An add-on instance id would change in that case; PVR has this problem today. Kodi stores the declared id, so paths also resolve while a server is offline.

A declared id must be:

- unique per instance: two users on one server need two ids;
- safe in paths: only `[a-z0-9._-]`;
- never purely numeric.

The name Kodi shows for an instance comes from the instance's settings.

### The local library is two instances

The local library is two instances of the `database` provider: `database/video` and `database/music`. They are two databases, each with its own schema, settings, scans and availability. A MySQL music database can be down while the video database is up.

Code that hasn't moved over to backends yet, such as JSON-RPC and the `VideoLibrary` and `AudioLibrary` events, can tell the two apart by the id. A single instance for both would work too, and a prototype did that. But those places would then have to work out the database from the type of each item, with exceptions such as music videos, which live in the video database.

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
    <capability type="progress" holders="tvshow season album"/>
    <capability type="userrating"/>
    <capability type="chooseart">
      <with type="uploadart"/>
    </capability>
    <capability type="refresh"/>
  </extension>

  <!-- a custom content type no shared type add-on declares yet, declared here -->
  <extension point="kodi.library.types">
    <contenttype id="x-podcasts" group="audio" label="30210">
      <itemtype id="x-podcast">
        <holds type="x-podcastepisode" shows="progress"/>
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

`content` lists the content types the add-on *can* serve: Kodi's own (`movies`, `tvshows`, `musicvideos`, `music`) and custom ones (`x-…`).

- A custom content type comes either from a type add-on that the backend imports, shared with other backends so that they mean the same content, or from a `kodi.library.types` extension in the backend's own `addon.xml`. Both are declared the same way ([Type declarations and custom types](browse-model.md#type-declarations-and-custom-types)).
- What an instance actually *has* is learned at runtime. Kodi asks when the instance connects, and change notifications keep it current. A server with only a movies library shows no TV show nodes.
- Kodi never asks a backend for a content type it doesn't serve or doesn't have.

Content types, media groups and type add-ons are described in [Browse model and identity](browse-model.md#content-types).

### The service

The backend itself is an object in the add-on's service script. The script registers it with Kodi and then waits for Kodi's calls. The backend stays resident while Kodi runs, so its connection, token, caches and websocket live in one process (see [How calls run](performance.md#how-calls-run)). The Python interface is shown below.

### Context menu entries

Actions that belong to one server, such as "add to the server's collection", aren't part of the backend interface. The add-on declares them as context menu entries (`kodi.context.item`) with a condition on the item's backend, as in the example. The entries for a backend instance itself (in `media://backends/` and in the `backends` library node) carry the instance's id too, so an add-on can offer actions for an instance there, such as wake-on-LAN.

A context menu script that needs to pass something to its running backend uses what Kodi already offers: a `JSONRPC.NotifyAll` message, which the backend's `xbmc.Monitor` receives, or a changed setting. A direct way to call the backend and get a reply through `kodilibrary` can be added once backend add-on authors ask for it.

### Settings and discovery

Each instance has its own settings, such as the server address and the user. They use the add-on instance settings, which only PVR clients use so far. Python add-ons need a small extension of the API for them; until then, a Python backend has just one instance. An optional discovery descriptor lets Kodi find servers in the network and offer the matching add-on ([roadmap](roadmap.md), phase 8).

## Capabilities

A capability is something the user can do with an item: mark it watched, rate it, choose its art. Kodi offers a capability that needs the backend only if the backend declared it, and never offers anything else. Dialogs, context menus and skins all ask the same place (`ListItem.Can(…)` for skins), whatever backend an item comes from.

### The capabilities

| Capability | What Kodi offers | How the backend answers |
|---|---|---|
| `progress` | finished marks, and the progress saved after playback. "Finished" is generic: the menus name it for the media, such as watched, played, listened to or read | update call: finish count, last used |
| `markfinished` | marking an item finished, such as "Mark as watched" | update call: finish count, last used |
| `markunfinished` | marking an item unfinished, such as "Mark as unwatched" | update call: finish count |
| `resume` | resuming items that play, and saving the current position when playback stops | update call: current position |
| `clearposition` | clearing an item's current position ("Reset resume position") | update call: current position |
| `userrating` | "Set my rating", the rating while playing | update call: user rating |
| `chooseart` | the art dialog | art calls to list the choices, update call to store the chosen image |
| `uploadart` | "Browse" in the art dialog, for an image file the user picks from Kodi's sources and drives. The backend reads the file through Kodi's file system and uploads it | update call: the image file |
| `addarttype` | "Add art type" in the art dialog, for art types the user names | update call: art of the new type |
| `editdetails` | editing an item's details, such as its title and sort title | update call: the details it carries, such as title and sort title |
| `refresh` | "Refresh" in the info dialogs | refresh call |
| `delete` | "Remove from library" | remove call |
| `sets` | an item's set: the set in the info dialog, going to the set, and listing the set's movies | listing call |
| `managesets` | adding a movie to a set or removing it, creating, renaming and removing sets | calls of their own |
| `variants` | an item's variants, such as its editions: the versions button, and the version manager to look at them | listing call |
| `managevariants` | adding, removing and changing variants, such as merging two items into variants of one | calls of their own |
| `setdefaultvariant` | choosing which variant of an item is its default | calls of their own |
| `extras` | an item's extras: the extras button, and listing them | listing call |
| `manageextras` | adding, removing and renaming extras | calls of their own |
| `tags` | an item's tags: showing them, and listing the items that have a tag | listing call |
| `managetags` | adding a tag to an item or removing it | calls of their own |

Some capabilities belong to another one, their main capability: they only make sense together with it. They are its sub-capabilities. Kodi keeps one table of them. Each sub-capability is either a member or an addition of its main capability:

| Sub-capability | Main capability | Kind |
|---|---|---|
| `markfinished`, `markunfinished`, `resume`, `clearposition` | `progress` | member |
| `uploadart`, `addarttype` | `chooseart` | addition |
| `managesets` | `sets` | addition |
| `managevariants`, `setdefaultvariant` | `variants` | addition |
| `manageextras` | `extras` | addition |
| `managetags` | `tags` | addition |

- A **member** comes with its main capability. An add-on that declares the main capability gets its members, unless it removes one.
- An **addition** has to be added. An add-on that declares the main capability gets it only if it says so.

Whether a sub-capability is a member or an addition is decided once, when Kodi introduces it, by one question: what does it need from the add-on?

- A sub-capability that needs work from the add-on beyond its main capability's is an addition, such as uploading a file for `uploadart`, or the calls that change sets, variants, extras and tags.
- A sub-capability that needs nothing beyond its main capability's work is a member, if the feature existed before Kodi checked it as a capability. Marking items finished or unfinished and clearing the position are such features: they existed, and go through the same update call as `progress`.
- A sub-capability that Kodi adds later and that involves the add-on, through its work or through data it lists, is an addition. So a new feature never reaches an add-on whose author hasn't checked that the service supports it.

Features Kodi handles alone, without any work or data of the add-on, such as adding an item to the favourites, are on for every item. An add-on or an item can still remove them, as it removes a member.

Kodi never offers a sub-capability without its main capability.

`sets`, `variants` and `extras` say that the backend gives these for its items, so Kodi may ask for them. Whether one item has any comes with the item: the counts a listing carries ([has links](library-model.md#has-links)). Kodi hides the button of an item whose count is 0, and looks them up when the user opens it where the count is unknown. Variants and extras can also come from providers other than the item's own backend, matched by external ids ([relations between nodes](library-model.md#relations-between-nodes)); Kodi offers them for an item whenever any provider has some.

Linking a TV show and scanning are management actions of the local database, not capabilities ([The local database as a self-contained backend](local-database-backend.md)).

### Declared per add-on

An add-on declares each capability as a `<capability>` element of its extension. Inside it, `<without>` removes a member and `<with>` adds an addition:

```xml
<!-- progress with all its members, handled as a whole for these holders -->
<capability type="progress" holders="tvshow season album"/>

<!-- a service that takes items marked finished, but never unfinished -->
<capability type="progress">
  <without type="markunfinished"/>
</capability>

<!-- the art dialog, with "Browse" -->
<capability type="chooseart">
  <with type="uploadart"/>
</capability>
```

- Elements nest one level deep, and their order doesn't matter.
- Kodi's table decides what a name is. A `<with>` that names a member, or a `<without>` that names an addition, is reported in the log and has no effect.
- A declaration covers every item of the backend. Where Kodi offers a capability is not the backend's concern: see [How Kodi answers](#how-kodi-answers).

`holders` names, for a capability, the types of holders the backend handles as a whole, such as `tvshow season` for `progress`. Marking such a holder finished or unfinished is one update of the holder, and the backend decides how to apply it to what it holds. For a holder of another type, Kodi updates the items it holds one by one. Which aspects a holder shows from what it holds, such as the watched counts of a season, is declared with the type ([type structure](browse-model.md#type-structure)), the same for every backend.

### Narrowed per item

A listed item may narrow what the add-on declared, for example for an item the service can't mark unfinished:

```python
item = kodilibrary.Item("4711", "movie")
item.setCapabilities(["-markunfinished"])
```

An item's list narrows what the add-on declared in one of two ways, or both:

- Names without a minus keep only these: `["userrating"]` leaves the item nothing but rating. For an add-on that declared `progress` with `markfinished`, `resume` and `clearposition`:
  - `["progress"]` keeps `progress` with all three, everything the add-on declared under it;
  - `["markfinished"]` keeps `markfinished` and `progress` itself, which it can't do without, but not `resume` or `clearposition`.
- Names with a minus remove a capability from what is kept, together with its sub-capabilities: `["-markunfinished"]` keeps everything else the add-on declared.

The order doesn't matter, and a minus always wins: `["progress", "-markunfinished"]` keeps `progress` with its declared members except marking unfinished. An item can never get anything the add-on didn't declare; such a name has no effect. A backend narrows where its server can't do something for an item, for example for genres it can't rename or remove.

### Across Kodi versions

The same version of an add-on can run on several versions of Kodi:

- Kodi ignores a capability it doesn't know, in `<capability>`, `<with>`, `<without>` and an item's list, and reports it in the debug log. A `<with>` for a feature an older Kodi doesn't have adds nothing, and a `<without>` removes nothing, which is right in both cases.
- Whether a sub-capability is a member or an addition never changes once it has been released. A capability that is renamed keeps its old name as an alias.

### How Kodi answers

Kodi answers "can this item do X" from what it already has, without calling the backend's server. Three layers answer in turn, each for what it owns, and an item can do X only if all three agree:

1. **The GUI** decides whether Kodi's windows, dialogs and menus offer X for such an item.
   - This is the same for every backend, the local library included. It is checked first, because it is the cheapest check. Dialogs, menus and skins ask this layer (`ListItem.Can(…)` for skins).
   - The actions behind the entries are the same for every item type, such as a rating or a title sent to the item's backend. What depends on the type is where an entry is offered: for example "Edit sort title" for movies, TV shows and sets, or "Refresh" in the music info dialog but not in the song info dialog.
   - Today each window, dialog and menu decides that by its own context. The goal is one place for these conditions, so that every window offering a capability applies the same ones. That is a step of its own.
2. **The library manager** applies the library's rules, which are the same for every backend:
   - the profile's write lock: a locked profile can't change anything;
   - a change of the item that is still waiting for its backend: the same change can't be made again until it is stored;
   - what follows from the library model: the variants of an item; and no write to a value merged by name across backends, such as a genre of the combined listing, because there is no single backend to store it.

   Every write goes through the library manager. It refuses what this layer and the backend don't allow, whoever asks: dialogs, JSON-RPC or jobs.
3. **The backend** answers for its own domain only: what it declared in `addon.xml`, narrowed by the item's own list if the item came with one, and what its items can do by themselves, such as resuming only items that play. A backend has no rules by item type for what the GUI does.

The GUI layer may ask the layers below it, but never the other way round: the library manager and the backends don't depend on the GUI.

Skins ask this while drawing every visible item, so it has to be fast, and the GUI thread never waits for a backend.

### Locks and parental controls

A backend serves its content already filtered by its server, for the user it logs in as; parental controls are the server's business. Kodi adds no lock of its own, because media source locks work by path and don't apply to backend items. Add-on settings are kept per profile, so each Kodi profile can log in as its own server user.

### Who stores what the user changes

A backend stores what its capabilities change, through its update call. Each aspect, such as progress, has exactly one source.

A backend that doesn't declare `progress` has no progress: Kodi ignores what it lists for it and keeps none itself, and its items offer no finished marks or resume. Kodi keeping such state for backends is a possible follow-up ([Playback paths and special listings](playback-and-listings.md#future-addition-item-state-kodi-keeps-for-backends)). A backend would then declare that it leaves an aspect to Kodi, so that a backend without progress stays different from one whose progress Kodi keeps.

### The write has the last word

A backend may still refuse a write it declared, for example for an item that became read-only on the server. Kodi reports a refusal to the user like a failure, and the item stays as it was.

## The interface

Every backend answers the same calls, whatever it is built with: the local databases and built-in clients in C++ (`ILibraryBackend`), add-ons in Python (`kodilibrary.Backend`), and binary add-ons later ([roadmap](roadmap.md), phase 7), which will be designed from the proven Python interface.

### The calls

| Call | When Kodi calls it | Takes | Answers | Required | Enabled by |
|---|---|---|---|---|---|
| **list** | every listing: the children of a node (or, when recursive, the nodes of a kind anywhere within it), narrowed by a query, sorted and paged; also several items by their ids | a [listing request](browse-model.md#nodes-and-the-listing-call) | the listed [records](library-model.md#record), in a listing of extras or related items each with its related link, and the total if the backend knows it; or a refusal | yes | |
| **get item** | wherever exactly one item is needed: an item that changed, the node a listing is about (which names it), the item an info dialog shows | a [reference](library-model.md#reference) and detail sets | the item's record, or nothing if the backend doesn't have it | yes | |
| **content types** | what it can serve; for add-ons this comes from `addon.xml` | | content types | yes | |
| **has content** | what it has, asked when it connects and after items were added or removed; drives `Library.HasContent()` and hides empty content types | a content type | yes, no, or "can't tell" | no | |
| **is available** | before calling it: an unavailable backend stays listed and marked, and requests to it fail at once | | yes or no | no | |
| **update** | a change the user made | a reference and the [changes](#the-calls) | stored, or refused | no | `progress`, `userrating`, `chooseart`, `editdetails` |
| **art types**, **art choices** | the art dialog: the art types of an item, then the images and folders to choose from | a reference; for the choices also an art type and a folder | art types; images and folders | no | `chooseart` |
| **refresh** | "Refresh": look up the item's information again | a reference | done, or failed | no | `refresh` |
| **remove** | "Remove from library"; what happens to the files is the backend's decision | a reference | done, or failed | no | `delete` |
| **resolve source** | when playback starts ([Playback paths](playback-and-listings.md#stable-item-paths-sources-resolved-at-play-time)) | a reference and the id of a part of a source | [playback options](playback-and-listings.md#kodi-builds-the-path-the-backend-resolves-the-source), the preferred first; none if it can't play the source | yes, for remote backends | |
| **art access** | once per session, for art given relative to the server ([Artwork](playback-and-listings.md#artwork)) | | the [access description](playback-and-listings.md#artwork), which Kodi keeps in memory only | no | |

In the other direction, the backend **reports changes** to Kodi (see below).

What a listing request carries, and what a listed item carries, is described in [Browse model and identity](browse-model.md).

- A listing also answers with its total where the backend knows it, and values answer with their totals where Kodi asks for them ([The total of a listing and of its values](browse-model.md#the-total-of-a-listing-and-of-its-values)).
- A backend applies every rule of a query, or it refuses the whole request. It never ignores a rule it can't apply ([Special listings are queries](playback-and-listings.md#special-listings-are-queries)).

The changes that the update call carries, one optional value per thing that can change:

| Property | Value | Description |
|---|---|---|
| progress | finish count, last used, current position and length; each optional | |
| user rating | number from 0 to 10, optional | 0 removes the rating |
| art | map of art type to image, optional | the image chosen for each art type: one the backend offered, or an image file the user picked (`uploadart`); empty removes the image |
| title | text, optional | |
| sort title | text, optional | |

A value that is missing stays as it is. One call carries everything that changed on one item. Relational features (sets, tags, variants) get calls of their own when they move to backends.

The progress of a holder, such as a TV show, season or album, is that of the items it holds, at any depth. An update of a holder's progress (for a type the backend declared in `holders`) applies to all of them.
- marked finished: every item that hasn't been finished gets a finish count of 1, with now as its last use
- marked unfinished: every item's finish count becomes 0
 
Either way their current positions are cleared. Kodi sends no other changes with it. Kodi offers marking a holder unfinished only if the backend has `markunfinished`.

### C++: `ILibraryBackend`

The local databases and built-in clients implement the calls as `ILibraryBackend`. Its items are `CFileItem`s at first. Once the [library model](library-model.md) is in place (phase 6), backends answer in records, and a `CFileItem` is built only for showing an item.

### Python: `kodilibrary.Backend`

An add-on subclasses `kodilibrary.Backend` and overrides the calls it supports. Some of what the C++ interface has as separate calls is declared in `addon.xml` instead: the content types and the capabilities. Add-ons answer in records ([library model](library-model.md#records)), and the bridge builds the list items Kodi works with.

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
            item.setTitle(movie.title)
            item.setArt({"poster": f"Items/{movie.id}/Images/Primary?tag={movie.tag}"})
            item.setExternalIds({"imdb": movie.imdb, "tmdb": movie.tmdb})
            item.setSource(kodilibrary.Source(movie.sourceId, "file", "video/x-matroska"))
            item.setProgress(movie.playCount, movie.lastPlayed)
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

    def update(self, reference, changes):     # progress, userrating, chooseart, editdetails
        if changes.hasUserRating():
            server.setRating(reference.getId(), changes.getUserRating())

    def listArtTypes(self, request): ...      # chooseart: request.addArtType("poster")
    def listArt(self, request): ...           # chooseart: request.addImage(url), addFolder(id, label)
    def refresh(self, reference): ...         # refresh
    def remove(self, reference): ...          # delete

backend = Backend()
if kodilibrary.register(backend, "srv-4f2a.anna"):   # the declared instance id
    backend.serve()                                  # answers Kodi's calls until Kodi stops
```

- A listing request lists the immediate children of its parent. `request.isRecursive()` asks for the nodes of its kind anywhere within the parent. A backend that can't answer that refuses it, and Kodi walks the levels itself.
- In a listing of extras or related items, the add-on answers with `request.addRelated(item, relatedType, position)` instead of `addItem()`, so each answer comes with its related link ([library model](library-model.md#link)).
- An exception in a call means that the call failed. A write that raises an exception is not stored.
- Calls arrive one after another on the service's thread, so add-on code needs no locking.
- `request.getDetails()` names the detail sets asked for, such as `"art"` or `"streamdetails"`. A backend may answer with more if it has the info anyway. If `request.isDetailsOnly()` is true, Kodi already has the items base data and needs only those detail sets. On such requests, each record may carry just its reference and the requested details.
- A listing gives its total with `request.setTotal()`: the number of items it matches without its page or limit. A value, such as a person or a genre, gives the total of the listing it leads to with `item.setTotal()`, when `request.getDetails()` contains `"total"`, and only where the backend counts exactly that number.
- An item without a source can't be played. Kodi uses the first source of an item until items can have several (phase 6.4).
- After a new token or address, the add-on calls `notifyAccessChanged()`, and Kodi asks `describeAccess()` again the next time it needs it.

Every class and method of `kodilibrary` is documented in its headers, from which Kodi's Python API reference is generated, as for the other Python modules.

### How calls run

Calls are synchronous: a backend answers on whatever thread asks, and Kodi never calls from the GUI thread. Kodi calls several backends in parallel for combined listings, stops waiting when the user cancels or leaves, and gives up on a backend after a deadline. The details are in [How calls run](performance.md#how-calls-run).

## Reporting changes

Whoever stores a change reports it, once, whatever caused it: a write from Kodi, a change made in the server's own web interface, or a sync. Kodi doesn't poll.

```python
ref = kodilibrary.Reference("movie", "4711")
backend.notifyChanged([ref], ["progress"])    # progress of one movie changed
backend.notifyChanged([ref])                  # anything may have changed
backend.notifyAdded([kodilibrary.Reference("episode", "981")])
backend.notifyRemoved([ref])
backend.notifyReplaced([(ref, kodilibrary.Reference("movie", "4712"))])  # matched again, new id
backend.notifyContentChanged("movies")        # many changes at once, e.g. after a scan
backend.notifyState(False)                    # the server went offline
```

The aspects in `notifyChanged()` are named like the capabilities. They are optional: they let Kodi end the busy state of just those aspects, and reload less. What Kodi does with the reports is described in [Change notifications](playback-and-listings.md#change-notifications).
