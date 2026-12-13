# Performance

Kodi also runs on small devices such as a Raspberry Pi 3, so the abstraction must not cost local-only setups anything noticeable. Estimates (from the code, not measured yet; a Pi 3 core is roughly 5–10× slower than a desktop core):

| Where | Cost | Notes |
|---|---|---|
| **Local library, per listing** | microseconds (a lookup and a virtual call) | against hundreds of milliseconds to seconds for SQL and building items of a large list on a Pi 3 |
| **Per capability check** (`ListItem.Can`, dialogs) | a few hundred nanoseconds on a Pi 3, visible items only | local items get a fast path without string building or locking |
| **Model record → `CFileItem`** | ~2–5 µs per item copied on a desktop, 15–40 µs on a Pi 3 (30–80 ms for 2,000 movies) | avoided by *moving* the info tag into the item; the database backend keeps building items directly |
| **Item reference** (three list item properties) | ~200–300 bytes per item | ~0.5 MB for 2,000 items |
| **Python backend, 2,000 items on a Pi 3** | plugin start 100–300 ms; request + JSON 0.5–1.5 s; building `ListItem`s 1–3 s; Kodi's side ~10–30 ms | the Python binding dominates, not the mapping |
| **Merging and sorting a combined listing** (4,000 items) | ~50–150 ms on a Pi 3 | article-aware string compares |
| **Relation hints** | nothing new | the database already computes "has versions / extras" per row; media servers send theirs |
| **Matching by external ids, locally** | an indexed lookup | `uniqueid(media_type, value)` is indexed |

## Work items that keep it fast

- **Paging:** backends are asked for a page (`start` / `end`), never the whole library.
- **Parallel backend calls:** combined views and smart playlists ask backends in parallel, so they wait for the slowest one, not for all of them in turn.
- **Caching:** backend listings are cached for a short time, so going back and forth between views doesn't ask the server again.
- **Timeouts and "include in combined views":** a slow or offline server mustn't stall the normal Movies view.
- **Visible items first:** artwork and stream details of backend items load for what's on screen first, not for the whole listing.
- **Interpreter reuse:** library backend add-ons should use `reuselanguageinvoker`.
- **No polling:** a condition whose answer isn't known yet (a backend answering in the background) is asked again at most once a second, not every frame.
- **Binary add-ons (phase 7)** skip the Python binding, which is the dominant cost; expect them to be around 10× faster for the same listing.
- **Benchmarks:** listing 500 / 2,000 / 10,000 movies locally, combined with an offline test backend, with and without paging, also run on a Pi 3.

## How calls run

### Synchronous calls, concurrency in Kodi

Backend calls are synchronous; concurrency is Kodi's job. A backend answers a call on whatever thread asks, and Kodi never calls from the GUI thread. Calls to one instance may arrive concurrently (documented in the binary API), so a slow listing doesn't block, for example, the play state written at playback stop.

### Parallel and progressive

**Parallel:** combined listings, smart playlists and special listings ask every backend at once and merge.

**Progressive results:** widgets update as each backend answers. Full windows wait up to the busy dialog threshold (500 ms), show what arrived and merge the rest once, keeping the focused item, with a "loading more from …" hint. After a deadline (e.g. 10 s) a backend is given up for that listing and the user is told; its late answer still fills the listing cache. This can be dropped again if it turns out impractical.

**Cancellation is cooperative:** when the user cancels or leaves, Kodi stops waiting and discards the answer. Binary backends can ask whether the call was cancelled.

### The GUI thread never waits

Skin conditions and counts answer from a cache or "unknown" and ask in the background, at most once a second. `Can()` answers from data that came with the listing.

### Writes

**Writes while the server is down** (play state, rating): the write fails, is logged and the user is told; the old state stays. There is no queue in Kodi; queueing writes for later is a possible nice to have.

**Edits from dialogs wait under the busy dialog:** rating, title, art, refresh and remove from an info dialog are sent while the busy dialog shows, so a failure is reported on the spot, while the user is still in the dialog.

**Writes without a dialog run in the background:** a rating while playing, the play state after playback, marking a TV show watched (one write per episode, from a job).

Either way the windows show the change once the backend reports it. A possible improvement, if a slow server makes the wait a nuisance or a dialog ever edits many items at once: write in the background too, with the busy state showing the pending write.

### Resident Python backends

Python backends become resident: the add-on's service registers a backend object, and Kodi calls its methods directly, as it does for `xbmc.Monitor` / `xbmc.Player`, instead of starting a plugin call per request. Connection, token, caches and the websocket live in one process, and change notifications come from the same object. This needs a new Python API, which also frees the Python side from `ListItem` / `CFileItem` as the carrier (see [Library backends](backends.md#python-kodilibrarybackend)). Calling backends like plugins (with `reuselanguageinvoker`) is only the prototype's stepping stone.

## Summary

Local-only setups pay nothing noticeable. What a Pi 3 user notices is remote backends, and there Python listing speed and network latency dominate; paging, caching, parallel calls and timeouts are required before backends ship, and binary add-ons are the long-term answer.
