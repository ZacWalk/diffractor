# Diffractor design

This document owns Diffractor's code design: its parts, the data each thread may touch, the threads and what passes
between them, and the invariants each subject's code keeps. [The product](product.md) owns what the user sees, each
subject document its subject, and the source the exact APIs.

Diffractor is a C17 photo, video and audio organizer for Windows and Linux, built on libdesktop's layers
([libdesktop's design](../../libdesktop/docs/design.md#the-layers)). Beside them it uses SQLite for the index, libfiles
for formats and metadata ([libfiles' design](../../libfiles/docs/design.md)), FFmpeg and libopenmpt for media, lib64
for the Commodore 64 ([lib64](../../lib64/README.md)) and libmug for faces
([libmug's design](../../libmug/docs/design.md)).

It keeps dd's rules for memory, threads and applications ([memory](../../dd/docs/memory.md#the-rules),
[threads](../../dd/docs/threads.md#the-rules), [applications](../../dd/docs/apps.md#the-design-in-brief)), and it is
the model the first two describe ([memory's model](../../dd/docs/memory.md#diffractor-the-model),
[threads' model](../../dd/docs/threads.md#diffractor-the-model)). Those sections explain the mechanisms. This document
says which of Diffractor's data uses each, who owns that data, which thread may touch it, how long it lives, and why.

## The parts

`src/` is flat. A file's prefix names its part, and the `Purpose` comment at the top of the file says what it holds:
route a task by this table, then by that comment.

| Files | What they own |
| --- | --- |
| `main.c` | The entry point, alone so the test program links its own (`tests/test_main.c`) |
| `app.c`, `app.h` | The frame: start and stop, the slots and the active view, the invalidation drain, key routing, the crash callback |
| `app_workers.c` | The queues, strands and database threads behind `df_async.h` |
| `app_commands.c`, `app_command_ids.h` | The command table, with its menus and keys |
| `app_command_line.c`, `app_command_status.c` | The command line; a long command's progress, cancel and result |
| `app_settings.c` | Settings, safe start and the profile folders |
| `app_text.c`, `app_text_english.c`, `app_text_ids.h`, `app_validate_po.c` | Translated text, and the translations' check |
| `app_sidebar.c`, `app_toolbar.c` | The sidebar; the title and status bars |
| `app_dialogs.c` | The update offer, the keyboard reference, About, index maintenance, sharing |
| `app_search.c`, `app_match.c` | Completions and predictions; fuzzy matching and its highlights |
| `app_mcp*.c` | Agent mode ([mcp.md](mcp.md)) |
| `app_import_batch.c`, `app_movie_batch.c`, `app_dup_report.c`, `app_gen_docs.c` | Work done without the window: imports, Movie projects' checks and renders, the duplicate report, the formats and codecs page |
| `app_record.c`, `app_tutorial.c` | What the screen recorders share, and the recorder that asks the UI thread for each frame; tutorial scripts |
| `app_crash_report.c` | Crash reports ([crash.md](crash.md)) |
| `app_util.c` | Rename templates, import and sync analysis, collections ([collections.md](collections.md)), sharing |
| `app_perf.c`, `app_resources.c`, `app_version.c` | The performance summary; embedded assets, such as the schema and the world map; the version |
| `app_build_*.c` | The variant: Store, package or desktop, and debug or release |
| `app_colors.h`, `app_icons.h` | The application's own colours; Fluent icon code points |
| `df_base.c`, `df_base.h`, `df_async.h` | The shared vocabulary - allocators, text, arrays, shared blocks, cancellation - and the posting API |
| `model.c`, `model.h`, `model_display.c`, `model_selection.c`, `model_internal.h` | The view state: what is listed, selected, shown and loading |
| `model_items.c` | Items, listings and the thumbnail store |
| `model_index*.c` | The index: scanning, the summary, duplicates |
| `model_search*.c`, `model_postings.c`, `model_tokenizer.c`, `model_related.c` | Search, the search index, and related items' nearest matches |
| `model_db*.c`, `model_tile_cache.c` | SQLite: the index's database and its packed properties, the face book, the map tile cache |
| `model_property.c`, `model_property_ids.h`, `model_dates.c`, `model_tags.c` | Properties, the date pack, tags |
| `model_location.c`, `model_locations.c`, `model_visits.c`, `model_explore.c` | GPS values, the gazetteer, visits, Explore ([locations.md](locations.md)) |
| `model_faces*.c` | Faces ([faces.md](faces.md)) |
| `model_movie.c`, `model_zoom.c`, `model_bulk_change.c`, `model_document.c` | The Movie document ([movie.md](movie.md)); zoom's maths ([zoom.md](zoom.md)); bulk changes, for Undo; the read-only text or hex document of a file no viewer shows |
| `view_*.c` | A view each: Items (`view_items.c`), the media view and its presentation on another screen (`view_media.c`), the strip (`view_selector.c`), the task views' row list (`view_list.c`), and the batch, edit, explore, faces, import, locate, map, movie, options, rename, sync, tag review and tags views |
| `ui_view.c`, `ui_view.h` | `df_view_ops`, the invalidation flags, bars and menus |
| Other `ui_*.c` | What the views share: gestures (`ui_controllers.c`), bar controls (`ui_controls.c`), dialogs, documents, canvas elements (`ui_elements.c`), the map engine and its tile cache (`ui_globe.c`, `ui_map_common.c`), panoramas, the C64, SID and tracker monitors, the music canvas, the plasma backdrop |
| `render_globe.c` | The globe's projection and rasteriser |
| `files*.c` | Reading and writing files ([file-io.md](file-io.md)): formats and thumbnails (`files.c`), HEIF and AVIF, JPEG XL, RAW through libfiles' LibRaw, and saving with sidecars, staging and rollback (`files_update.c`) |
| `metadata.c` | EXIF, IPTC, XMP and ICC ([metadata.md](metadata.md)) |
| `media_edit.c` | Edits applied to pixels |
| `av*.c` | FFmpeg demuxing, decoding and conversion; the player; the SID and tracker renderers and their PCM stream; subtitles; deinterlacing; the visualiser; the movie writer |
| `platform_*.c` | Windows: hardware video decoding, the scanner, CD burning, wallpaper, the shell's properties and thumbnails, Media Foundation's movie writer, portable devices, recording. Linux: the stand-ins and glue, FFmpeg's movie writer, MTP over libmtp ([linux.md](linux.md)) |
| `crypto*.c` | HMAC-SHA1, CRC32C, FNV-1a, MD5, SHA-1 and SHA-256, and the DCT perceptual hash |
| `util_*.c` | The crash-files list, shared types (counters, hand-off queues, status sinks), a KD-tree, spelling, word counts and XML character references, top-N, ZIP |
| `src/Res/` | Icons, fonts, maps and `create_tables.sql` |
| `tests/` | The tests ([testing.md](testing.md#taxonomy)) |
| `tools/` | `lint_repo.ps1`, the sweep ([testing.md](testing.md#the-sweep)), generators and checks |
| `cmake/` | The build's modules and the pinned dependencies ([dd's build](../../dd/docs/build.md#dependencies)) |

## Data

Every block Diffractor allocates has one owner, and each kind of data keeps to one of the mechanisms dd describes
([memory's model](../../dd/docs/memory.md#diffractor-the-model)). This section says which.

### Memory

- **Two allocators.** `df_alloc()` answers the allocator for the calling thread's work: sys's heap in a run, and in a
  test the tally the runner installs with `df_alloc_use` around each test, on the test's thread
  ([dd's testing](../../dd/docs/testing.md#allocation)). A block records the allocator it came from and goes back to
  it. `df_alloc_process()` is always sys's heap, and never in a test's tally. `df_alloc_for(tag)` and
  `df_alloc_process_for(tag)` are the same two, with their live bytes counted for the performance summary's Memory
  rows: a large consumer allocates through its `df_memory_tag`.
- **What lives for the process** comes from `df_alloc_process()`, so no test's tally counts what outlasts the test: the
  intern pool, the translations, settings' favourite searches, the file formats' tables, the thumbnail store's tables,
  the face networks (only while in use), the gazetteer's tables, the crash-files list, the gallery's texture cache, the
  arrays of Items, the media view and the strip, visits work, and the player's tone-map table, scalers and PCM streams.
  Callers such as `df_view_state_instance` pass that allocator explicitly; app code does not swap the test allocator.
- **Caps.** Copied text has fixed caps: `DF_PATH_CAP` (4096 bytes), and the name, line and message caps beside it.
  `df_text_copy` cuts at a UTF-8 boundary. `df_path_copy` answers empty when a path does not fit, because a cut path
  names another file.
- **Interned text.** `df_intern_checked` answers the process's one copy of a string, kept until `df_intern_shutdown`:
  any thread, under a short lock, case kept. It refuses text over `DF_INTERN_MAX` (128 KiB, which only metadata
  reaches) with `DD_TOO_LARGE` and refused memory with `DD_NO_MEMORY`, answering empty for both. `df_intern` answers
  empty for over-long text, logged once, and stops the program when memory is refused, since an empty path in place
  of a real one could move or delete the wrong file. `df_is_interned` tells an interned string from another.
  A record kept in number, as the index keeps its files, holds text as a `df_interned`: a 32-bit place in the pool, 0
  for empty, equal exactly where the text is. Code reads and passes `dd_string`; `df_interned_of` and
  `df_interned_text` convert, the second without a lock. A `df_interned` means nothing in another run and is never
  written to disk. Records hold text as it was read, and it is translated as it is shown.
- **Shared details.** What few files have, or many have alike (audio, video, copyright, colour and book fields), is a
  `df_item_details`, interned whole: a file holds the 32-bit place of its combination. Each new combination stays for
  the run, so code changes a copy and sets it once with `df_item_metadata_set_details`, never a field at a time.
- **Kept searches.** A `df_search` is a fixed 7 KB, for working with. What keeps many, as the sidebar does, keeps
  `df_packed_search`: an immutable shared block of only the parts the search has.

### Arrays and bindings

- `df_array` holds plain records that double as they grow, used by one thread at a time. A pointer into it is good
  until the next push, insert, append or reserve. Its `generation` is unique in the process, renewed whenever the
  records move, and 0 once they are freed.
- A view binds an array's records through `df_array_tag`, which carries that generation. Once the records move or are
  freed, libdesktop refuses the binding, or stops the program before reading it: a stale binding never reads freed
  memory or another array's records. The `df_array` itself must outlive the binding, so its owner unbinds first:
  `df_view_items_unbind_listing` makes Items stop borrowing the listing before the model clears, rebuilds or frees it.
- `df_hash` is open addressing over non-zero 64-bit keys, one thread at a time; paths are keyed by
  `df_hash_string_nocase`.

### Items and listings

- `df_item` is plain data. Its folder, a `df_index_folder`, is retained by whoever holds the item (`df_item_set`), and
  its encoded thumbnail and cover art are shared blocks it retains (`df_item_thumbnail`, `df_item_set_thumbnail`).
- Workers answer `df_query_item`s, plain records handed to the UI thread in batches.
- A `df_index_folder` is immutable: a change publishes a new block for the folder. Its `content_revision` rises with
  each change to that folder. The folder table assigns a fresh `search_revision` for new folders and search-relevant
  changes, never reusing a revision after erasing a folder. Other changes, such as duplicate counts or picture hashes
  that search reads live, keep the revision.
- `df_index_state_all_folders` appends retained folders to its caller's list. The caller owns the list and releases
  every appended folder even if a later append fails.
- `df_listing` is the result set a view binds: Items' current folder or search result. It holds the item records,
  their lookup by key, the folders it retains, the order they show in, the groups over that order, and a
  `generation`. The UI thread owns and writes it. While the tiles bind it in place, its arrays change only through the
  listing's functions, which the view follows with a new binding. `df_listing_clear` empties it and raises the
  generation; work posted against the listing compares the generation it started with, and drops a stale result.

### The view state

- `df_view_state` is what the window lists, selects, shows and loads: one static instance, made on first use, which
  `df_view_state_bind` gives the index and the player. Only the UI thread reads or writes it; a worker gets copies in
  its payload, or retained blocks.
- `df_display_state` (`model_display.h`) is a shared block for what the media view shows. It retains the player's
  session and the texture states of the one or two items shown (`selected_texture1`, `selected_texture2`). Its
  `av_generation` is the UI thread's, bumped whenever the session is torn down or superseded: an open that completes
  after a bump closes the session it opened instead of showing it.
- `df_texture_state` is a shown item's picture: the bytes read from its file, the surfaces decoded from it, and the
  textures the views draw. Only the UI thread touches it, except `preview_rendering` and `decode_cancel`, which a
  decode on a worker touches atomically. The worker's task holds a reference and posts its result back; it never
  writes the state. The state owns `tex`, `vid_tex`, `zoom_texture`, `panorama_tex` and `panorama_gpu_tex` in the
  window's texture table; `last_draw_tex` and `fade_out_tex` only borrow one of them.
- The display keeps the textures of the items shown last in `recent_textures` (`DF_MAX_RECENT_TEXTURES`, 5), newest
  first. Past `DF_MAX_TEXTURE_BYTES` (256 MiB) of decoded bytes not on screen, the oldest not on screen are released
  (`df_retained_texture_eviction_indexes`); a texture on screen counts nothing. No texture is wider or taller than
  `DF_MAX_TEXTURE_DIMENSION` (16384).

### Shared data

A block several threads read is a `df_shared`: one allocation from `df_shared_alloc`, or `df_shared_alloc_in` for
another allocator, whose header holds its count, kind, size and allocator, its release function, and its link while it
waits for the UI thread. The maker fills it once; then any thread may retain and release it, every holder reads it
only, and retaining or releasing a block that is not live fails a check. A reader checks `kind` before it casts, and
every kind is listed in one enum, `df_shared_kind` in `df_base.h`, so no two collide. A few kinds are channels between
an owner and its workers rather than data: what they share after they are made is atomics, or under the block's own
lock.

| Kinds (`DF_SHARED_`) | Made by | Held by | Last release |
| --- | --- | --- | --- |
| `IMAGE`, `BYTES` | Any thread | Tile surfaces, staged textures, cover art, payloads | Any thread |
| `ENCODED_IMAGE` | `files.c` | Items' thumbnails and cover art, thumbnail results, the folder-art cache | Any thread |
| `GROUP_NAME_SNAPSHOT` | `files.c` | The `groups_by_name` slot: file groups by name | Any thread |
| `CHANNEL_LAYOUT`, `TONE_MAP_LUT`, `AV_*` | `av_format.c`, `av_player.c` | The player's queues and slots; the display state retains the session | Any thread |
| `SID_RENDER`, `TRACKER_*` | `av_sid.c`, `av_tracker.c` | The monitors | Any thread |
| `TEXTURE_STATE`, `DISPLAY_STATE` | The UI thread | The view state, and the decode tasks working for it | **The UI thread** |
| `METADATA_EDITS`, `BULK_CHANGE` | `model_bulk_change.c` | Undo | Any thread |
| `VISITS_WORK`, `VISIT_TIMELINE` | `model_selection.c`, `model_visits.c` | Visits work | Any thread |
| `INDEX_FOLDER`, `INDEX_PROGRESS_SNAPSHOT` | The index | The folder slots, listings and items; `indexing_progress` | Any thread |
| `FOLDER_SET`, `INDEX_HISTOGRAMS`, `INDEX_METADATA_SUMMARY`, `INDEX_FOLDER_LIST`, `SEARCH_INDEX` | The summary and search-index passes | The index's summary, under `summary_rw` | Any thread |
| `ON_THIS_DAY_EXCLUSIONS` | `model_search.c` | The `g_on_this_day_exclusions` slot | Any thread |
| `EXPLORE_MODEL` | `model_explore.c` | Explore, handed over by `df_ui_post_owned` | Any thread |
| `FACE_*`, `FACES_*` | `model_faces*.c`, `view_faces.c` | Face search's slots, and Faces | Any thread |
| `COMMAND_STATUS`, `VIEW_COMMAND_STATUS` | `app_command_status.c`, `view_list.c` | A long command's dialog or task view, and its worker | Any thread |
| `DEST_LIVENESS`, `FRAME_REQUEST`, `TUTORIAL_LOAD_GUARD`, `MOVIE_RENDER_CONTROL`, `MAP_TILE_LIVENESS` | `app_search.c`, `app_record.c`, `app_tutorial.c`, `view_movie.c`, `ui_map_common.c` | An owner and its workers: atomics saying the owner is gone, or what it wants | Any thread |
| `MAP_TILE_ENTRY`, `MAP_TILE_DOWNLOADS`, `MAP_MARKER_SNAPSHOT` | `ui_map_common.c` | The map: tiles in its cache, its download queue, its markers | Any thread |

**Releases on the UI thread.** The last release of a `TEXTURE_STATE` or `DISPLAY_STATE` removes the state's textures
from the window's texture table, which only the UI thread may change. When another thread makes that release, it is
handed to the UI thread: the hooks `df_shared_set_ui_release_hooks` installs (`must_defer`, `wake`) are in place from
`df_async_start` to `df_async_stop`, and the UI thread runs what waits with `df_shared_release_deferred`, oldest first,
when woken and once more at the end. Where no UI thread runs, as in a headless test, the release runs where it is made
and only forgets the textures, which the table gives back when it is destroyed (`df_ui_textures` is null there). Every
other kind's last release runs on whichever thread makes it, so a kind whose release must touch UI-thread state joins
the two in `kind_releases_on_ui` (`df_base.c`).

**Slots.** A `df_shared_slot` publishes one block while others read it: `df_shared_slot_load` answers it retained,
`df_shared_slot_store` puts another and releases the old, and `df_shared_slot_replace` swaps only while the slot still
holds the expected block. Slots share 64 striped locks, held only for the swap.

| Slot | Holds |
| --- | --- |
| A folder's entry in `df_index_items` | Its `INDEX_FOLDER`. `df_index_items_replace_if` publishes only while the entry holds the expected block at the expected `content_revision` |
| `indexing_progress` | The index's progress snapshot |
| `active_store_slot`, `active_overview_slot` | Face search's store and overview |
| `thread_session` | The player's session, for its threads |
| `frame_sessions` | The sessions that read single frames |
| `info_slot`, `subtitle_state_slot` | A session's `df_av_info_snapshot` and `df_av_subtitle_snapshot` |
| `groups_by_name` | File groups by name |
| `g_on_this_day_exclusions` | On this day's exclusions |

The translations are published by one atomic pointer store (`sys_atomic_store_uptr`).

**Locks.** Mutable data that readers and writers share has a lock of its own
([threads' locks](../../dd/docs/threads.md#locks)):

| Lock | Guards |
| --- | --- |
| `df_index_items`' `rw` | The folder table's structure, in chunks of `DF_INDEX_FOLDER_CHUNK_CAP` (256). A reader loads a folder's slot under the shared lock, then reads the block without it. `df_index_items_replace` and `df_index_items_update_folder` run on any thread, serialised by the exclusive lock; an update clones the block, edits the clone, raises its revisions and stores it |
| `summary_rw` | The index's summary and the search index, with `summary_generation`; readers retain the search index under the shared lock |
| `predictions_lock` | Search predictions |
| `face_restamps_rw`, `deferred_validations_rw` | Face restamps; validations waiting for the index |
| `visible_plan.mutex` | The plan for decoding the visible items |
| `stats.database_size_lock` | The database's size and path, published together by the database thread and copied together before the UI formats them |
| The scan I/O gate's mutex | Which index and face reads run ([The index and search](#the-index-and-search)) |
| `db_writes`' lock | The database's write queue, a `df_handoff_queue` |
| `ui_map_common.c`'s mutexes | The tile cache, each tile entry, the download queue |
| `df_crash_files_db`'s `mtx` | The crash-files list |

**Flags between threads.** `df_index_state` keeps its progress flags and counters as atomics any thread reads:
`scanning_items`, `thumbnailing_items`, `detecting`, `indexing`, `searching`, `fully_loaded`, `rederive_pending`,
`collection_discovery_complete`, `cache_items_loaded`, `folders_indexed`, `phash_batches`, `duplicates_changed`,
`duplicates_settled`, `offline_thumbnail_batch` and `has_face_restamps`. `cache_loaded_event` is set once the cached
items are loaded. `write_claims` and `deferred_modified_scans` are the UI thread's.

## Threads

Work runs on libdesktop's task pool in strands, on two database threads, on the player's threads and on the UI thread
([threads' model](../../dd/docs/threads.md#diffractor-the-model)). `app_workers.c` sets them up behind `df_async.h`:
the rest of the program posts to a `df_queue` and never names a strand or a thread.

### Queues and strands

There are 30 queues. `df_async_start` makes the pool, clamp(processors * 2, 4, 32) threads, and maps the queues to
strands (at most `DF_SCHEDULER_MAX_STRANDS`, 32). Each queue's ring holds `DF_QUEUE_RING_CAP` (512) tasks; a post to a
full one answers `DD_LIMIT`.

| Strand | Queues (`DF_QUEUE_`) | Priority | At a time |
| --- | --- | --- | --- |
| Disk | `SCAN_DISPLAYED_ITEMS`, `SCAN_MODIFIED_ITEMS`, `SCAN_FOLDER`, `CRC`, served in that order | Background | 1 |
| Index compute | `INDEX_PRESENCE_SINGLE`, `SIDEBAR`, `INDEX_PREDICTIONS_SINGLE`, `INDEX_SUMMARY_SINGLE` | Normal | 1 |
| A strand each | `THUMBNAIL_DECODE`, `THUMBNAIL_STAGE` | Normal | clamp(processors / 2, 2, 8) |
| A strand each | `AUTO_COMPLETE`, `LOAD`, `LOAD_RAW`, `RENDER`, `RENDER_DISPLAY`, `QUERY`, `INDEX_SEARCH_SINGLE`, `MEDIA_PREVIEW` | Interactive | 1 |
| A strand each | `WORK`, `AGENT` | Normal | 1 |
| A strand each | `CLOUD`, `INDEX`, `WEB`, `FACES_OVERVIEW`, `LOCATION` | Background | 1 |
| Map tiles | `MAP_TILE` | Normal | `DF_MAP_TILE_WORKERS`: twice `DF_MAP_TILE_DOWNLOADS` (2), so a stored tile decodes while downloads wait |
| Faces | `FACES` | Bulk | 1 |
| Face work | `FACES_WORK` | Bulk | clamp(processors / 2, 1, 8) |
| Threads of their own | `DATABASE` ("database"), `TILE_DB` ("map tile database") | - | 1 |

- **The disk strand** serialises background reads, so a spinning disk is never asked for two places at once; the
  displayed items' scans go first.
- **The index-compute strand** runs, one at a time, the four passes that read the whole index and publish to the
  sidebar.
- **Single requests.** `LOAD_RAW`, the four `INDEX_*_SINGLE` queues and `AUTO_COMPLETE` keep only the newest request:
  a post drops what waits. A dropped task never runs, so its payload owns nothing, and a request that is a block goes
  through `df_async_post_latest` ([Posting work](#posting-work)).
- **Debounce.** `df_async_post_after` replaces a waiting post and delays it: the summary and predictions by
  `DF_SUMMARY_DEBOUNCE_MS` (333 ms), the search index by `DF_SEARCH_INDEX_DEBOUNCE_MS` (1000 ms), so a burst of
  changes costs one pass.

### Posting work

- **Payloads.** A task's payload is at most `DF_TASK_PAYLOAD` (48 bytes, `SYS_TASK_PAYLOAD`), copied at the post.
  Every post names its payload with `DF_PAYLOAD`, which fails the build when the payload outgrows it.
  Task and discard callbacks copy those bytes into a typed local with `memcpy`; the queue and UI mailbox need not
  align them for a pointer or struct.
- **Answers.** `df_async_post` answers `DD_INVALID_ARGUMENT` for a payload too long or no function, `DD_LIMIT` for a
  full queue, and `DD_CANCELLED` once `df_async_stop` has begun; the task then does not run.
- **Owned posts.** `df_async_post_owned` gives the task a heap block: whatever the answer, the caller gives the block
  up. Its release function frees the block and undoes what the post set up, both on refusal (on the posting thread)
  and when a worker stops before running the task. A copied payload with its own references uses
  `df_async_post_with_discard`: the caller cleans up a refused post; discard cleans up an accepted task that will
  not run. Callbacks must be safe on any thread and must not wait for worker progress. An owned block's releaser
  may make a plain `df_ui_post` but never an owned one.
- **Newest wins.** `df_latest` holds the newest request's block for a single-request queue, where a dropped task
  cannot free what it carried. `df_async_post_latest` leaves the block there, releasing the one an older post left,
  and posts a task that takes it with `df_latest_take`; a task that finds none returns, because an older task already
  ran the newest request. The index's presence requests (`presence_request`) and RAW loads (`g_raw_load`) use it, and
  `df_latest_clear` releases what waits when its owner goes. `df_async_waiting` counts what waits.

### Back to the UI thread

A worker hands its result to the UI thread, which applies it
([threads' applying results](../../dd/docs/threads.md#applying-results)).

- `df_ui_post` copies a payload to the UI thread. When it fails - `DD_NOT_FOUND` with no main window and no test mode,
  `DD_LIMIT` or `DD_NO_MEMORY` when the mailbox can take no more - the result is dropped, and whatever the completion
  would have settled, a pending flag or a count, is the caller's to settle.
- `df_ui_post_owned` hands a block over as `df_async_post_owned` does, released on the poster's thread when refused.
- A **parcel** (`df_ui_parcel`, posted by `df_ui_post_parcel`) is a completion that must not be lost. It is part of the
  block it delivers, so posting one allocates nothing and cannot fail: when the mailbox refuses it, it is parked, and
  `df_ui_deliver_parked` runs what is parked from the frame's tick, `df_async_drain` and `df_async_drain_ui`. A parked
  parcel can arrive after later posts, so its function checks that what it completes is still wanted. Parcels carry
  staged thumbnails and what the player's host posts by default (`df_av_host`'s `post_ui`).
- **Command status** keeps one retained pending entry per command. Its UI post only wakes the drain, so a refused
  post leaves completion available to the frame's tick. After joining the producers, shutdown releases pending
  entries and their status-dialog holds without invoking completion callbacks.
- Each post reaches the UI thread as one `DF_POST_TOKEN_CALL` to the mailbox view (`df_async_set_mailbox`), whose
  callback passes it to `df_async_deliver`.

### Currency and cancellation

A result is applied only while it is still current ([threads' currency](../../dd/docs/threads.md#currency)).

- **Generations** mark which request a result answers: the listing's `generation`, `load_generation` for a shown item's
  load, `surface_generation` for staged thumbnails, `av_generation` for the player's session, `summary_generation`,
  `predictions_generation` and `selection_generation`. A completion compares the generation it carries, and drops a
  stale result.
- **Cancellation.** A `df_cancel` lets its owner stop work whose result it will not use. `df_cancel_begin` cancels what
  began before and answers a new generation for the work it starts, which polls `df_cancelled` with it;
  `df_cancel_current` answers the current generation. Any thread may call them. The player's opens (`open_cancel`),
  the texture state's decode (`decode_cancel`), the search box's counts (`count_version`), the update dialog
  (`update_state.cancel`), the listed-folder scan (`g_scan_listed_cancel`) and the visits work each have one.
- **A search** (`start_open_query`) posts an owned query to `QUERY`. Its results come back in batches of
  `df_query_item` by `df_ui_post_owned`, and the UI thread checks the token and the search (`df_search_eq`) before it
  applies them and calls `df_frame_search_complete`. When the post is refused, `open_query_pending` is set and the
  frame's tick tries again.
- **A load** posts a `df_tex_load_msg`, owned, to `LOAD`; a RAW file goes by `df_async_post_latest` to `LOAD_RAW`. The
  result comes back, owned, to `df_texture_state_complete_load`: a stale `load_generation` is dropped, a picture too
  large is marked so at once, a failed RAW decode keeps what is shown, and any other failure is tried up to three times
  before it is marked failed. A decode is sized to the texture budget first (`clamp_to_texture_budget`). When the UI
  refuses a normal load or display decode result, the worker frees it immediately and marks a retry only if its
  generation is still current. The texture's refresh retries the load without spending an attempt, or requests
  another draw for the decode.

### The UI thread

`df_is_ui_thread()` is true on the thread that runs the loop (`pf_is_ui_thread`), or in a test on the thread that set
the mode. The model's UI-thread functions check it (`LD_CHECK`) in `model.c`, `model_display.c`, `model_document.c`,
`model_items.c`, `model_selection.c`, `model_index.c`, `model_index_scan.c`, `model_index_duplicates.c` and
`model_db.c`, and in `view_locate.c`. The completions' word and folder searches check the reverse, as they block on
the index (`df_index_state_auto_complete_words`, `df_index_state_auto_complete_folders`).

### Threads of their own

- **The player** (`av_player.c`) runs three threads: "media read" takes `df_av_player_cmd`s from its queue under
  `queue_mutex`, seeks and reads; "media decode_video" and "media decode_audio" decode. Its session reaches them
  through the `thread_session` slot, under `thread_mutex`. Its host (`df_av_host`) posts to the UI thread through
  `post_ui`, which defaults to parcels, and its `invalidate_view` is safe on any thread. Playback is
  [movie.md](movie.md)'s and [rendering.md](rendering.md#backends)'s.
- **The Commodore 64** runs on lib64's session (`c64_session_start`, from `df_view_state_start_c64`); its picture
  callback (`c64_picture_ready_cb`) raises `DF_VIEW_INVALID_ANIMATIONS`.
- **The recorder** records on a thread of its own. On Windows it copies the window as the desktop shows it
  (`platform_win_record.c`); on Linux it asks the UI thread for each frame at a steady rate (`app_record.c`).
- **The database threads** run `db_worker_thread_main` ([The database](#the-database)).
- **The crash reporter's thread** runs `df_on_crash` while the crashed thread waits ([Crash-loop
  protection](#crash-loop-protection)).

### Stopping

`df_async_stop_pool` (UI thread) stops the pool and the face workers and keeps the database threads, which serve the
writes that remain. `df_async_stop` then takes no new posts, drops what waits, waits for what runs, runs each served
database thread's stopping hook, and runs the releases still waiting for the UI thread.

### In tests

- **Modes.** `df_async_set_mode` makes the caller the UI thread and runs posts on threads (`DF_ASYNC_THREADS`), at once
  (`DF_ASYNC_INLINE`) or when the test drains them (`DF_ASYNC_DEFERRED`). A change to any mode but deferred drops
  what waits, releasing owned blocks and parking parcels. `df_async_mode_now` answers the mode.
- **Databases.** `df_async_set_test_database` and `df_async_set_test_tile_db` give the database queues a database;
  without one, the inline and deferred modes drop their tasks.
- **Control.** `df_async_defer_queue_for_tests`, `df_async_refuse_queue_for_tests` and `df_async_refuse_ui_for_tests`
  hold or refuse posts; `df_async_drain`, `df_async_drain_ui`, `df_async_run_next` and `df_async_pending_ui_count` run
  and count them.
- **State.** `df_view_state_set_test_instance` gives a test its own view state; the allocator is the runner's tally
  ([Memory](#memory)).

### The database

SQLite is built with `SQLITE_THREADSAFE=2` (`cmake/vendored/sqlite.cmake`): it locks no connection, so each
connection belongs to one thread for its life.

| Connection | Module | Thread | File |
| --- | --- | --- | --- |
| The index | `model_db.c` (`df_database`) | `DATABASE` | `diffractor-cache.db` (`DF_INDEX_DATABASE_NAME`), in the cache folder |
| The face book | `model_db_faces.c` | `DATABASE` | `diffractor-people.db`, in the data folder |
| The import history | `model_db.c` (`df_import_history`) | The thread that runs an import without the index (`df_run_import_batch`) | The index's file, beside the index's own connection in this process or another |
| The tile cache | `model_tile_cache.c` | `TILE_DB` | `map-tiles-cache.db`, beside the index |

- **Containment.** Only `model_db*.c`, `model_tile_cache.c` and the tests call `sqlite3_`: `tools/lint_repo.ps1`'s
  `sqlite-containment` rule fails any other source that does, so a connection's thread is one module's to keep.
- **The index's thread.** A `df_database` belongs to the database thread, checked on entry (`is_db_thread`), but for
  `df_database_make_thumbnail_request(s)`, which the UI thread calls, and `df_database_has_errors` and
  `df_database_is_open`. The thread opens the face book, then the index, in the starting hook `app.c` gives
  `df_async_serve_database`; a failure posts the cache's load completion and a failure dialog, owned, to the UI
  thread. After each batch of tasks the thread performs the queued writes (`df_database_perform_writes`), and its
  stopping hook performs the last ones and destroys the database.
- **Serving.** Posts to a database queue wait until it is served, up to the ring's capacity.
  `df_async_serve_database` answers `DD_EXISTS` once the queue is served, and `DD_CANCELLED` once stopping.
- **Writes.** Item writes go through `db_writes`, a `df_handoff_queue` any thread fills
  (`df_index_state_enqueue_db_write`, `df_index_state_enqueue_db_writes`); a push into an empty queue posts one
  `db_wake_task` to the database thread.
- **Settings.** The index's connection waits 1000 ms when busy, journals with WAL (DELETE where WAL is refused), turns
  `trusted_schema` off, maps 64 MiB on 64-bit builds, and optimizes once a day. The import history waits
  `DF_IMPORT_HISTORY_BUSY_MS` (10 s), as the index's writer may hold the file.
- **The face book's writer.** One process writes the face book: the one holding its instance lock
  (`sys_instance_lock`, named `Diffractor.Faces.` and a SHA-256). Another opens a shared, read-only book and polls it
  every 2 seconds (`poll_database_faces_task`).
- **The tile cache** keeps at most `DF_TILE_CACHE_MAX_BYTES` (256 MiB), a tile at least
  `DF_TILE_CACHE_MIN_RETENTION_DAYS` (7, OpenStreetMap's policy), and none unused for 30 days. It prunes every 256
  writes and commits per batch. A tile's row id packs its zoom and coordinates (z << 40 | x << 20 | y).
- **The schema.** `create_tables.sql` (`src/Res/`) makes the tables. `DF_DB_METADATA_VERSION` (9) versions what the
  cache derives from files, and `g_metadata_changes` says what each version changed. On open,
  `df_database_upgrade_cached_metadata` compares the stored version: a newer one is reset to the current, and logged;
  an equal one needs nothing; version 1 rescans for the date pack; from 3, only what changed since is rescanned
  (`df_database_request_rescan_since`); any other invalidates every cached value
  (`df_database_invalidate_cached_metadata`).

## State and views

The window is libdesktop's views in slots ([apps' views in slots](../../dd/docs/apps.md#views-in-slots),
[one callback per view](../../dd/docs/apps.md#one-callback-per-view)); the product's structure is
[product.md](product.md#application-structure)'s.

- **Slots.** The main window (`DF_WINDOW_MAIN`) has six: `DF_SLOT_TITLE`, `DF_SLOT_STATUS`, `DF_SLOT_SIDEBAR`,
  `DF_SLOT_STRIP`, `DF_SLOT_CLIENT` and `DF_SLOT_TOOLS`. `DF_WINDOW_OTHER_SCREEN` is a presentation window on another
  screen, showing the presentation view (`df_view_presentation_ops`) in its one slot. The active view fills the main
  window's client slot.
- **One table per view.** Each view module defines one const `df_view_ops`: its type, its view block and its callback,
  which are required, and the entry points the frame calls, each optional - `activate`, `deactivate`, `refresh`,
  `items_changed`, `display_changed`, `can_exit`, `escape`, `bars`, `context_menu`, `key_down` and others. A null
  entry point does its documented default.
- **Switching.** `df_frame_view_changed` shows or hides the strip. When the client slot holds another view, it
  deactivates that view, sets the client slot (and for Faces its panel in the tools slot), activates the new view with
  its extent, trims the thumbnails to what is in view, moves the focus, and invalidates the layouts, the command state,
  the media elements, the tooltip, the controller and the address. Without a window, as in a test, it only remembers
  the view.
- **Only the active view hears changes.** `items_changed` and `display_changed` reach the active view alone, and the
  strip, which follows the display (`df_view_selector_display_changed`). A view reads what it shows from the view
  state each time it activates, never from what it kept from its last activation.
- **Forgetting.** A view that keeps a pointer to a view state forgets it in `df_frame_forget_view_state`, which the
  model calls as the state is freed, so none reads it freed.
- **One thread.** The views and the view state are the UI thread's. A view hands work to a queue and hears the result
  through a post ([Back to the UI thread](#back-to-the-ui-thread)).

## Hit testing

- libdesktop hits a surface's views, then their controls, the deepest first, and a control keeps its own press
  ([libdesktop's ui](../../libdesktop/docs/ui.md)). Diffractor adds hit testing only for what it draws itself.
- The gallery is libdesktop's tiles kind (`UI_TILES`), which hits its own tiles.
- Views that draw a canvas - the sidebar, the map, the strip and the Movie view - hit what they draw, and end a drag
  or press when they lose the pointer's capture (`UI_IN_CAPTURE_LOST`).
- Drawn elements answer their own hits: map markers (`df_map_engine_hit_test_marker`), ratings (`df_rating_hit`), and
  faces on a picture (`df_picture_faces_hit`).
- `ui_controllers.h` holds gesture helpers that the tests drive - `df_drag_gesture`, which Escape cancels,
  `df_rubber_band`, `df_hover_dwell`, and the selection and handle moves; of them the views use `df_edge_scroll_step`,
  in the movie timeline. `df_hit_test_context` and `df_click_controller` in `ui_view.h` serve tests alone.
- What the selection controls target, and in which order, is [selection-controls.md](selection-controls.md)'s.

## View invalidation

- **Flags.** A change is announced by raising flags - the 31 of `df_view_invalid` (`ui_view.h`) and
  `DF_VIEW_INVALID_SCRUBBER` - with `df_frame_invalidate_view`, on any thread. The flags are or-ed into one atomic
  word, and one post (`DF_POST_TOKEN_INVALIDATE`, made only while none is pending) wakes the UI thread. When that post
  is refused, the pending mark clears and the frame's tick drains instead.
- **The drain.** On the UI thread, `df_frame_complete_pending_events` takes the flags in a fixed order and runs each
  one's handler: `FONT_SIZE`, `STATUS`, `ANIMATIONS`, `OPTIONS_SAVE`, `DUPLICATE_COUNTS`, `REFRESH_ITEMS`,
  `SELECTOR_FILTER`, `SELECTION_LIST`, `IMAGE_COMPARE`, `SCREEN_SAVER`, `SIDEBAR`, `SIDEBAR_FILE_TYPES_AND_DATES`,
  `SIDEBAR_DRIVES`, `SIDEBAR_COUNTS`, `INDEX_SUMMARY`, `FACES`, `MEDIA_ELEMENTS`, `COMMAND_STATE`, `ITEM_SCAN`,
  `PRESENCE`, `GROUP_LAYOUT` and `GROUP_LAYOUT_COMPLETE`, `ADDRESS`, `APP_LAYOUT`, `VIEW_LAYOUT`, `INDEX_REBUILD` or
  `INDEX`, `FOCUS_ITEM_VISIBLE`, `VIEW_REDRAW` with `SCRUBBER`, and `CONTROLLER` and `TOOLTIP` last.
- **Handlers raise flags.** A handler may raise others: `FACES` raises `REFRESH_ITEMS` and `SIDEBAR_COUNTS`, and
  `DUPLICATE_COUNTS` raises `REFRESH_ITEMS` while duplicates are shown. A flag later in the order is taken by the same
  drain; one earlier, by the drain its raise posts.
- **Re-entry.** Nested more than `DF_MAX_REENTRANCY_DEPTH` (8) levels deep, the drain only marks itself deferred
  (`pending_events_deferred`), and the outermost level posts again.
- **Rules.** Flags coalesce, so a burst of changes costs one drain; a handler is idempotent, so running it again
  changes nothing more; paint reads no SQLite and no file, only what is already loaded; and a change raises the
  narrowest flag that covers it.

## The index and search

The index is built by workers and read through published blocks; what the user does with it is
[product.md](product.md#navigation-and-search)'s.

- **Folders.** `df_index_items` holds a `df_index_folder` per folder, up to `DF_MAX_FOLDERS_TO_INDEX` (100000). A scan
  builds a new block and publishes it with `df_index_items_replace_if`, which refuses when another publish came first;
  a reader keeps the block it loaded for as long as it needs it.
- **Scanning.** The disk strand reads ([Queues and strands](#queues-and-strands)). A thumbnail the index keeps is at
  most `DF_THUMBNAIL_MAX_BYTES` (256 KiB). Decodes for the visible items run at most `max_visible_decodes()` at once -
  twice clamp(processors / 4, 1, 4) - with at most `DF_MAX_VISIBLE_DECODE_BYTES` (256 MiB) in flight.
- **The scan I/O gate.** Indexing and face search share the disks through one gate (`df_scan_io_gate`;
  `df_index_state_scan_io_start` and `df_index_state_scan_io_end`). A read that is not seek-free is held back by any
  read of the other side; a seek-free read only by the other side's reads that are not. The index waits for its turn,
  while face search's try is refused and comes back later, so indexing comes first. `df_scan_storage_probe_seek_free`
  answers false for a remote or unknown volume. Face search also waits while items are scanning (`scanning_items`),
  and keeps at most `DF_FACES_MAX_BYTES_IN_FLIGHT` (256 MiB) read ahead ([faces.md](faces.md)).
- **The summary** - folder sets, histograms, the metadata summary, the folder list - is made by debounced passes on
  the index-compute strand. Each request raises `summary_generation` and posts a pass; a pass a newer request
  overtakes stops, and a finished pass swaps its parts in under `summary_rw`, raises `SIDEBAR_COUNTS` and queues the
  search index.
- **The search index** is built on `INDEX_SEARCH_SINGLE` without the index's locks, and `publish_search_index` swaps
  it in under `summary_rw` and raises `SIDEBAR_COUNTS`. It records the `search_revision` of each folder and the
  `location_version`, `format_signature` and `date_day` the snapshot is built from. A search scans any folder that
  has changed since (`df_search_index_view_init`) and scans the whole captured folder list if it cannot prepare
  the evaluator's list.
  `df_search_index_is_indexed_term` says which terms it answers.

## Thumbnails

Thumbnails pass through three stores, each with its owner and budget
([rendering's budgets](rendering.md#image-budgets)).

- **Encoded, in the items.** An item holds its encoded thumbnail (`ENCODED_IMAGE`), read from the database or made by a
  scan.
- **Decoded, as tile surfaces.** A `df_tile_surface` (`surface`, `version`, `needs_stage`, `staging`) is what a tile
  draws - its cover art's surface, else its thumbnail's - lent for the paint that asks. Its `version` changes whenever
  the surface does, so a texture made from one version is never drawn for another. `needs_stage` says the images have
  no surface and none is coming, `staging` that a decode is on its way. `df_item_request_tile_surface` stages the
  decode a tile needs: `df_item_stage_thumbnail_surface` decodes on `THUMBNAIL_STAGE`, and the result comes back as a
  parcel that lands, by key, in every live copy of the item, checked against `surface_generation`, so the item that
  asked need not outlive the decode.
- **Textures, in the gallery.** The gallery's cache (`df_thumb_cache_entry`) holds up to `DF_THUMB_CACHE_SLOTS` (512)
  textures in `DF_THUMB_CACHE_BUDGET` (64 MiB), keyed by item, surface `version` and rotation; the hover frame by the
  file's modified time.

**Sidebar and Explore previews.** `df_index_request_preview` reads the matching cached thumbnail on `DATABASE`
and decodes it on `THUMBNAIL_DECODE`. A miss goes to the disk strand, which can use either an encoded thumbnail
or a scan's pixels. The UI checks the request, path, file revision and rotation before keeping the picture.
The sidebar keeps one picture; Explore shares its timeline cache with its bubbles.

**The read path.** When the tiles scroll, the gallery makes its window (`update_visible_window`): the page from its
centre out, then up to half a page either side, nearest first, the side the view scrolls towards before the other, or
the two in turn when it is still. The index loads the window's thumbnails in that order
(`df_index_state_load_visible_thumbnails`), and every 1.5 seconds the tick asks again for what the window still lacks
(`retry_visible_thumbnails`). The disk strand reads a thumbnail's source (`df_files_read_thumbnail_source`) and posts
it, owned, to `THUMBNAIL_DECODE` (`decode_visible_thumbnail_task`); RAW files, video, audio and failed reads go to a
full scan of the item (`df_index_state_scan_item`). A generic icon from the shell is retried up to
`DF_MAX_SHELL_THUMBNAIL_RETRIES` (8) times, as cloud providers make a thumbnail some time after upload.
Database answers, query completion and generated thumbnails return as parcels: a full UI mailbox delays delivery
until the frame's next tick rather than discarding pixels or leaving an item's query marked in flight.

**The trim.** `df_item_trim_thumbnails` (UI thread) keeps the store within budget around what is in view, which a
`df_thumb_keep` describes: the listing, the window of its order the view shows (`first` and `count`), and the items
the display shows (`display_keys`). It releases surfaces more than a window's length from the window, and images once
the nearer ones fill three quarters of the budget, and removes every entry no live copy needs; entry pointers do not
survive it. A copy that is shown, selected, a folder, or waiting on a load or a decode keeps everything; a copy whose
images go loses its flags for them, and asks the database again when it is next shown. The budget,
`DF_MAX_THUMBNAIL_BYTES` (32 MiB), is for encoded thumbnails across the whole result set, fixed rather than scaled to
the machine: what it buys is scroll-back without a database hop. `df_item_thumbnails_need_trim` answers true once the
images are over budget and have grown by a quarter of it since the last trim, so the trim runs in steps. The frame's
tick calls `df_view_items_trim_offscreen`, which trims when the tiles have moved half a page from the window the last
trim kept, show another listing, or the store needs it; a view switch forces one.

## Files and media

How files are read and written is [file-io.md](file-io.md)'s, and metadata [metadata.md](metadata.md)'s. Pictures,
video and audio on screen are rendering's: its [backends](rendering.md#backends),
[budgets](rendering.md#image-budgets), [subtitles](rendering.md#subtitles) and
[colour profiles](rendering.md#colour-profiles). The Movie document is [movie.md](movie.md)'s, collections
[collections.md](collections.md)'s.

- **File handles.** Before an operation changes files the display may hold open, `df_detach_file_handles_begin`
  closes the display's file and its media session, remembering the item shown and whether it played;
  `df_detach_file_handles_end` reopens it, unless `df_detach_file_handles_keep_display_closed` said not to. Guards
  nest. While one is open, previews do not start, and `REFRESH_ITEMS` waits, raised again until the last guard ends.
- **Media sessions.** The player's session, the sessions that read single frames and each session's information and
  subtitles are published in slots ([Shared data](#shared-data)), so the UI thread reads them while the player's
  threads replace them.
- **MTP.** On Linux, phones and cameras come through libmtp (`platform_linux_mtp.c`; [linux.md](linux.md)). libmtp
  shares neither a device between threads nor its USB interface between handles, so one call at a time holds a
  device, and another waits, or gives up when its token cancels. A copy is written to a staging name beside the
  destination (`.diffractor-stage-%08x-%08x.tmp`), reserved first so no other file takes it. Tests replace libmtp's
  backend (`df_mtp_backend`) with `df_mtp_test_set_backend`.

## Settings and the network

- **Settings.** `df_setting()` answers the one settings block, a static instance. The UI thread writes it, at start-up
  and in Options ([product.md](product.md#options)); workers may read its read-only fields once the settings are read.
  In a test `pf_settings()` is null, so `df_settings_read` keeps the defaults and `df_settings_write` does nothing, and
  no test touches the user's settings.
- **Folders.** The index and the tile cache live in the cache folder (`df_app_cache_folder`), the face book in the data
  folder (`df_app_data_folder`). `-profile:<folder>` (`df_use_profile_folder`) puts them in a folder of the caller's;
  when that folder cannot be formed, the program quits with exit code 2 rather than use the user's own.
- **The network.** Every use asks `df_network_allowed()` first: the update check at start-up, the update dialog's
  check and download, About's upload of the logs (`send_info_worker`), crash reports while an agent runs, and map
  tiles. An agent session allows it only with `-mcp-allow:network` ([mcp.md](mcp.md)).
- **At start-up** `check_for_updates_and_location` posts `send_crash_reports_task` to `WEB` unless this is a Store
  build, and `update_check_web_task` on the first run of a day when the settings ask for it, the network is allowed
  and no package manager updates the program (`df_package_updates`).
- **Update checks** accept a release only from the response's top-level `current_version`, in `1.27.4` or `127.4`
  form with an optional build. A failed check leaves the last offer intact. A manual check and its download return
  by UI parcel so a busy mailbox cannot strand the dialog.
- **Windows setup** runs as the current user in the running copy's folder. Before changing files, setup and uninstall
  ask current and legacy Diffractor windows to close and wait for each process to exit. If it stays open, save and
  close it, then retry, or cancel. Silent setup stops instead. `deploy` verifies both public installer downloads
  against the staged files; complete that check before advertising the new version.
- **Variants.** The build picks the variant by the files it compiles, not by a define: `app_build_store.c` (the
  Store), `app_build_package.c` (packages, not on Windows; `df_package_updates()` is true), or `app_build_desktop.c`;
  and `app_build_debug.c` or `app_build_release.c`. `df_store_build()`, `df_debug_build()` and
  `df_run_reports_to_diffractor()` answer what the variant chose.

## Crash-loop protection

A file that crashes Diffractor must not crash it again at the next start, and a setting that crashes it before the
user can act must not hold it in a loop. Reporting is [crash.md](crash.md)'s, and the renderer's own recovery
[rendering.md](rendering.md#resilience)'s.

- **The list.** `df_crash_files()` is made on first use from `diffractor-files-that-crash.txt`, beside the program if
  it is there, else in the system's data folder, and read with no lock once made. Each line is `<tag>\t<path>`, the
  tag the release line ("128" for 1.28.0). It holds at most `DF_CRASH_FILES_MAX_ENTRIES` (512), is read up to 1 MiB,
  and is keyed by `df_hash_string_nocase`. A listed file is not scanned again.
- **Open files.** The index's workers record each file they read or decode - an item's scan, a thumbnail's source, a
  picture's hash - with `df_crash_files_add_open`, which interns the path before it takes the lock and answers 0 when
  there is no room, and remove it with `df_crash_files_remove_open`. A start also records the files a previous run's
  crash report names, before any work reads the list.
- **At the crash.** `df_on_crash` runs on the crash reporter's thread once the report is written, while the crashed
  thread waits a bounded time; only the first crash records. It allocates nothing, and waits at most
  `CRASH_LOCK_WAIT_NS` (500 ms) for the list's lock, which the crashed thread may hold; then it appends what the
  crashed thread had open, or every open file where it had none, and logs them. A Store build writes no report, as its
  crashes reach the publisher through Windows Error Reporting, but its reporter calls `df_on_crash` all the same
  (`crash_notify_only`), so the files are listed.
- **Safe start.** A start settles once the window is up and the loop has gone idle (`mark_startup_settled`). Only the
  process holding the startup scope counts its attempt (`df_decide_startup`), since launches overlap; after
  `DF_MAX_UNSETTLED_STARTS` (2) starts in a row that never settled, the next resets presentation to its defaults and
  turns the graphics path off (`df_settings_reset_presentation`: `use_gpu`, `use_d3d11va`). Two, because one unsettled
  start is also what a kill or a power loss during launch looks like.
- **Hardware video decoding.** A run that crashed while decoding video on the GPU leaves libdesktop's
  `SYS_GUARD_HW_VIDEO_DECODE` guard set; the next start turns `use_d3d11va` off and keeps GPU rendering
  (`apply_gpu_crash_guard`).

## Where this lives

| Part | Where |
| --- | --- |
| Allocators, text, arrays, shared blocks, slots, cancellation | [df_base.h](../src/df_base.h), [df_base.c](../src/df_base.c) |
| Queues, strands, posts, parcels, test modes | [df_async.h](../src/df_async.h), [app_workers.c](../src/app_workers.c) |
| The frame, slots, invalidation drain, safe start, crash callback | [app.h](../src/app.h), [app.c](../src/app.c), [app_settings.h](../src/app_settings.h) |
| View operations and invalidation flags | [ui_view.h](../src/ui_view.h) |
| The view state and texture states | [model.h](../src/model.h), [model.c](../src/model.c), [model_display.h](../src/model_display.h), [model_selection.c](../src/model_selection.c) |
| Items, listings, tile surfaces, the trim | [model_items.h](../src/model_items.h), [model_items.c](../src/model_items.c) |
| The gallery and its texture cache | [view_items.c](../src/view_items.c) |
| The index, its locks and flags | [model_index.h](../src/model_index.h), [model_index.c](../src/model_index.c), [model_index_scan.c](../src/model_index_scan.c), [model_index_summary.c](../src/model_index_summary.c) |
| The scan I/O gate | [model_faces_search.h](../src/model_faces_search.h), [model_faces_search.c](../src/model_faces_search.c) |
| The search index | [model_search_index.h](../src/model_search_index.h), [model_search_index.c](../src/model_search_index.c) |
| The database connections | [model_db.h](../src/model_db.h), [model_db.c](../src/model_db.c), [model_db_faces.c](../src/model_db_faces.c), [model_tile_cache.c](../src/model_tile_cache.c) |
| The player's threads | [av_player.h](../src/av_player.h), [av_player.c](../src/av_player.c) |
| Map tiles | [ui_map_common.c](../src/ui_map_common.c) |
| Gesture helpers | [ui_controllers.h](../src/ui_controllers.h) |
| MTP | [platform_linux_mtp.c](../src/platform_linux_mtp.c) |
| The crash-files list | [util_crash_files_db.h](../src/util_crash_files_db.h), [util_crash_files_db.c](../src/util_crash_files_db.c) |
| SQLite's containment | [lint_repo.ps1](../tools/lint_repo.ps1) |
