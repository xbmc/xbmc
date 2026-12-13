# Implications and compatibility

**Hard rule:** without a library backend enabled, nothing changes. Listings, paths, smart playlists and skins behave exactly as before, and tests pin the output.

| Area | What changes | Compatibility risk |
|---|---|---|
| **Library core** (new) | manager, backends, model record, providers, relation resolving | none, new code |
| **Local database** | stays as it is; the database backend adapts it to the model; schema unchanged | low |
| **Paths and listings** | `media://` (new), library nodes, smart playlists listing from every backend; `videodb://` / `musicdb://` stay local | behaviour changes only once a backend is enabled |
| **Item identity** | references instead of database ids wherever code asks "which item is this" | **main risk:** code that silently does nothing for items without a database id |
| **GUI windows and dialogs** | library windows, info dialogs, context menus, "Manage", version and set managers, the version chooser, view states for `media://`, the filter dialog, watched filters | moderate: many places assume database ids or `videodb://` paths |
| **Playback** | variant chooser with items from several providers, resume and play state per variant, saving after playback, stream details, playlists and party mode with backend items | moderate |
| **Skins** | new labels (`ListItem.Backend*`), `media://` paths for combined views; `ListItem.DBID` is empty for backend items; relation flags from other providers may arrive late | skins with hard-coded `videodb://` paths keep working but show the local library only; `DBID`-based actions don't apply to backend items |
| **Python add-ons** | new add-on type and protocol; plugins can't set the reserved reference properties; add-on instances need a small API extension | scripts and context-menu add-ons that identify items by database id don't apply to backend items |
| **Other services** | Kodi's own UPnP server and NFO export serve the local library; scanning and cleaning stay database-only | expectation gaps, no breakage |
| **Locks and profiles** | media source locks work by path and don't cover backend content; read-only profiles vs. play state kept on a server | **privacy gap** until backends get a lock of their own |
| **Performance** | combined views ask every backend; network latency; paging across backends | slow servers slow combined views down; needs per-instance "include in combined views" and timeouts |

**What changes for users and skins once a backend is enabled**

- Smart playlists and the library's filter nodes include remote items; grouped listings (genres, years, …) point at `media://` paths.
- Backend items have no database id, so `DBID`-based skin actions, scripts and context-menu add-ons don't apply to them.
- Estuary moves to `library://` / `media://` paths; other skins keep their database paths and show the local library there until they switch.

**Biggest risks**

- **The identity audit.** Everything that identifies items by database id (`CVideoInfoTag::m_iDbId`, file ids, show ids, …) either moves to references or must be shown never to see backend items.
- **The lock gap.** Locked media sources don't protect a server's content; this needs a lock per backend instance or per profile before backends ship to users.

The model record itself is mostly internal C++ churn: the binary add-on API doesn't expose `CFileItem`, and the Python `ListItem` API stays. Only phase 9's optional deprecation of `videodb://` / `musicdb://` would break skins and scripts on purpose, and only if wanted.
