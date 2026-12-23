# Diffractor Collections

This document owns the collection: what it is, how membership is decided and changed, what membership earns, and
where its edge is reported. [product.md](product.md) owns the interaction rules, and [design.md](design.md) the
index's architecture, its threads and its data flow.

## 1. What a collection is

**A collection is a declaration, not an accumulation**: a short list of included root folders plus a list of
exclusions. It records no per-file decisions, and nothing a user does while browsing adds to it.

## 2. What follows from it

1. **Membership belongs to the folder, not to the file.** A file is in because it sits under an included root that is
   not excluded; moving it in or out joins or leaves. There is no "add to library" step: the filesystem stays the
   user's organizing tool. Import is a file operation, not a membership one: its results join only when their
   destination folder is already a member.
2. **The declaration is small enough to read and reverse**: the user sees all of it, can tell why any folder is or is
   not in, and changes it by editing a line.
3. **Everything derived is rebuildable.** The index is a cache over files that remain the authority; deleting it costs
   time, not information. A membership change changes what is *known*, never what *exists*.

## 3. Deciding membership

### 3.1 Includes

Roots come from two places and combine into one set:

- **Well-known folders** offered as switches: Pictures, Videos, Music, Dropbox photos, and OneDrive's Pictures, Video
  and Music. A switch for a folder the system does not have contributes nothing.
- **Other folders**, one per line.

An include takes its subfolders unless its folder is set, in [Options](product.md#options), to leave them out: then
only the files directly in it are members, and a folder made below it later stays out. The setting belongs to a folder
named by path - a well-known folder or another folder's line - and is saved with the collection; a folder taken out of
the collection keeps none to come back with. Saving a change to the roots, exclusions or subfolder settings
starts a new index walk. Search results refresh when it finishes. Naming a folder and its descendant does not double-count.

A line that is not an existing path is read as a **device or volume label**, since a missing path usually means
detached storage: a collection defined by label survives re-plugging a drive whose letter changes, and one defined by
`E:\` does not. A **server** path (`\\server\share`) that does not answer stays a root, and any other line that names
nothing is passed over. Every walk reads the lines again, and a device change starts one. A drive named only by its
label takes its subfolders: the setting belongs to a path, and a label names none.

### 3.2 Excludes

A line prefixed with `-` excludes, in three forms:

| Form | Example | Meaning |
|---|---|---|
| Full path | `-c:\photos\secret` | That folder and its subtree. |
| Folder name | `-secret` | Any folder with that name, anywhere in the collection. |
| Wildcard | `-proxy*` | Any folder whose name matches, anywhere in the collection. |

Excludes apply during the walk, so an excluded folder is never entered; name and wildcard excludes remove recurring
by-product folders - caches, proxies, dot-folders - without listing each. A full-path exclude is recorded **whether or
not the path exists**, or one that vanished while its drive was detached would let the next walk pull in the very
folder the user removed.

### 3.3 The resulting rule

A folder is in the collection when it is an included root, or is reached without crossing an exclude from a root that
takes its subfolders: membership is the union of the roots, each by its own setting, less the excludes. A root that
leaves out its subfolders still passes them on where another root reaches through it, and a root below it takes its
own as it is set to. A full-path exclude does not reach a root named inside it, and removes a root that names the same
folder. A file is in when its folder is. Nothing else confers membership - not viewing, searching, editing or
importing.

The walk is bounded: past 100,000 folders it stops rather than growing without limit, and does not count itself
complete, so nothing it did not reach is forgotten.

### 3.4 Folders that are known but not members

Browsing an outside folder makes Diffractor aware of it, for navigation and completion. **Awareness is not
membership**: a visited folder adds nothing to collection aggregates, is never a source of copies for redundancy
reporting, and does not make its files report as members.

A search that names a folder reads that folder wherever it is, a member or not: its own items, or with `**` everything
under it. Only a search of the whole collection stops at the collection's edge, so only its empty listing says so; one
naming a folder whose matches lie in its subfolders says that instead ([product.md](product.md#navigation-and-search)).

### 3.5 What a folder holds

A collection folder can say what it holds, in [Options](product.md#options): films and TV shows, personal recordings,
music, or - the default - whatever each file's name says. The setting reaches every folder beneath unless a deeper one
has its own. It changes how a video is read - film or episode, and so the date it files under
([metadata.md](metadata.md#films-episodes-and-music)) - never membership.

## 4. Changing a collection

A change to the declaration changes what is known; it never moves, copies, renames, deletes or writes a file, and a
removed folder's files stay reachable by browsing. Being a re-derivation, not a migration, it cannot lose user data and
needs no confirmation on those grounds; it costs a walk and a scan, so it is progressive rather than modal: browsing
stays usable and results improve as it takes effect. A folder named twice by different means stays until both are
removed. Re-adding a folder the index still knows is cheap: what is known is reconciled with the filesystem, not
rebuilt.

## 5. What membership earns

Every whole-collection capability is defined over members only, and described by its owning document:

| Capability | What membership provides |
|---|---|
| Search | Terms resolve against the index across every member folder at once. |
| Navigation aggregates | Dates, tags, ratings, labels, locations, media types, folders and drives are counted over members. |
| Duplicate search | Copies are identified over members only ([§7](#7-redundancy-one-relation-three-questions)). |
| [Related items](product.md#related-items) | What else belongs with an item is answered from members only. |
| [Presence](product.md#collection-presence) | An outside file is compared against members: "do I already have this?". |
| Import and Sync | Each names a collection side, so its direction and effect are stated against a defined set; what membership leaves out, Sync leaves alone on both sides, as it does an excluded folder. |
| Totals | "The collection contains N items" means something because N has an inspectable definition. |

A scope outside the collection cannot honestly offer these. That it is outside is reported plainly, not shown as
silently empty aggregates, and where the report explains an empty or partial result it carries the action that would
widen the collection.

## 6. The collection's edge

Two reports live at the boundary and must not be confused:

- **Membership** is a fact about a folder: cheap, exact, never probabilistic.
- **[Presence](product.md#collection-presence)** is an assessment of content: for an outside file, are there likely
  copies inside, newer or older? It is evidence-based and states its confidence as *possible*.

Membership never implies uniqueness - whether a member has copies is
[§7](#7-redundancy-one-relation-three-questions)'s question - and presence never implies a recommendation: it supports
an import decision, and is no deletion verdict, keeper choice or addition to a command's target
([§7.4](#74-what-redundancy-reporting-will-not-do)).

**An incomplete collection may not publish an absence.** While indexing is incomplete the answer is "Checking
presence...", not "no possible copy identified": a confident wrong negative is the exact input to a decision to delete
or re-import.

## 7. Redundancy: one relation, three questions

A collection accumulates copies - by import, by sync, by a camera emptied twice, by folders added years after they were
filled. Three surfaces report them, differing only in what is compared:

| Surface | Question | Compares |
|---|---|---|
| [Presence](product.md#collection-presence) | Do I already have this? | One outside file against the collection. |
| [Related items](product.md#related-items) | What else belongs with this one? | One member against the collection. |
| Duplicate search | Where is the collection redundant? | The collection against itself. |

They are one relation at three scales and **may never disagree about a pair**: if two files are copies, every surface
able to see both says so at the same strength, including when only one of them is a member.

### 7.1 Evidence grades

A copy claim states how it was reached, in one of three grades, strongest first:

| Grade | Evidence | Claim |
|---|---|---|
| **Identical** | Equal size and equal checksum. | Certain: the files are interchangeable. |
| **Same file** | The same name and the same capture date - for a file that states none, its creation time. For audio and video, the same name and size suffice too. | Near certain: one file in two places. |
| **Same picture** | Different bytes whose pictures match at the same capture time, compared at every quarter turn. | Possible: a re-encode, re-save, resize or rotation. |

The grade is reported, never collapsed into "duplicate": *certain* and *possible* support different decisions - a safe
deletion against a judgement call. A rotated copy is a copy, but a crop is a different picture and is not claimed, and
an image with too little detail to identify - a blank frame, a solid colour, a plain scanned page - is never claimed as
the same picture as anything.

### 7.2 Groups are proven; similarities are anchored

Identity is transitive, so **the Identical and Same file grades form groups of any size**, asserting only what was
established. Similarity is not: A may match B and B match C while A and C are plainly different, and chained findings
let a set grow without limit however strict each comparison is. **Same picture is anchored, not chained**: every item
presented with an anchor was compared against that anchor. An anchor may have several possible copies; what is
forbidden is an item that joined only by resembling another member. Anchoring bounds how unlike the members are, not
how many there are, which is [§7.3](#73-capture-time-is-not-identity)'s subject.

### 7.3 Capture time is not identity

Capture time is recorded to the second and cameras shoot faster, so a shared capture time is **not** evidence of
copying: a burst's frames share one timestamp and resemble each other at least as much as a re-encode resembles its
original - and the narrowing that finds re-encodes selects burst frames by construction.

- **Frames from one burst are not copies of one another.** A picture matching more than two others *in the same
  orientation* under one timestamp is a burst frame: the size of the crowd, not the closeness of any pair, identifies
  it, and the whole capture time is declined rather than reported in part. More than eight pictures under one
  timestamp are continuous shooting, declined without a comparison. A match that needed a quarter turn is never burst
  evidence: continuous shooting does not produce a rotated frame.
- **A shared capture time never stands alone.** It narrows what is worth comparing and is never itself a claim. Shape
  narrows further: a picture whose neighbours under one timestamp are all a different shape is not compared at all,
  and a transposed neighbour - a quarter turn swaps width and height - counts as the same shape.

Presence judges an outside file by the same crowd rule against the same capture time, so the boundary and the whole
answer alike.

### 7.4 What redundancy reporting will not do

- **Choose a keeper.** Which copy survives carries taste - a trusted folder, a readable name, the edited version - so
  the candidates are put side by side for the user to decide.
- **Enlarge a target.** Being reported as a copy never adds an item to a command's target
  ([product.md](product.md#user-mental-model)).
- **Publish an absence from an incomplete collection** ([§6](#6-the-collections-edge)), on any of the three surfaces.
- **Persist a verdict.** Redundancy is recomputed from current evidence, so a better comparison changes the answers,
  and a disputed grouping is fixed in the comparison, not by migrating data. A duplicate search on screen follows the
  recount: a file whose last copy was deleted leaves it without a refresh.
- **Resolve in bulk.** There is no "remove all duplicates": it would have to choose keepers, act partly on *possible*
  claims, and could not be previewed item by item at the scale where it would be worth having.

## 8. Truth, staleness, and honesty

The collection is a cache over storage the user can change behind Diffractor's back, kept from becoming a second truth
by three rules:

1. **Files are authoritative; the index is derived.** Where they disagree the file wins and the index is corrected;
   metadata written to a file or sidecar is the record.
2. **Knowledge is retained when storage is not reachable.** A member folder on a detached or offline drive stays a
   member, and what is known of it stays searchable rather than deleted.
3. **Incompleteness is disclosed, not hidden.** Results improve progressively while browsing stays usable, a surface
   whose results may be incomplete says so, and completed work replaces provisional results without navigation or
   restart.

[product.md](product.md#collection-presence) owns presence wording and confidence, and the relations a
[related search](product.md#related-items) reports; the copy relation they share, its grades and their parity are owned
here. Place resolution belongs to [locations.md](locations.md), the index and its scanning to
[design.md](design.md#the-index-and-search), and how a metadata write reaches disk to [file-io.md](file-io.md).

## Where this lives

| Collection subject | Source |
|---|---|
| The declared folders, whether each takes its subfolders, and what each holds | [app_settings.h](../src/app_settings.h)'s `df_settings_index` and [app_settings.c](../src/app_settings.c); [view_options.c](../src/view_options.c) edits them, its rows from `df_collection_root_folders` |
| Roots, excludes, labels and servers read from the declaration | [app_settings.c](../src/app_settings.c)'s `df_index_folders`, [app.c](../src/app.c)'s `df_parse_more_folders`, [app_util.c](../src/app_util.c)'s `df_is_excluded` |
| The walk, and what a folder holds | [model_index_scan.c](../src/model_index_scan.c)'s `df_index_state_index_folders`, bounded by `DF_MAX_FOLDERS_TO_INDEX`, and `df_index_state_library_kind_of` |
| Membership and the collection edge | [model_index.h](../src/model_index.h)'s `df_index_state`; [model_index.c](../src/model_index.c)'s `df_collection_includes_folder` and `df_collection_takes_subfolders`, the rule read from the declaration alone |
| Sync's collection side | [app_util.c](../src/app_util.c)'s `df_sync_analysis` |
| The indexed record a member earns | [model_items.h](../src/model_items.h) - `df_index_file`, `df_index_folder` |
| Duplicate grouping and the perceptual stage | [model_index_duplicates.c](../src/model_index_duplicates.c) - `df_index_state_update_predictions`, with the crowd limits in [model_index_duplicates.h](../src/model_index_duplicates.h); [app_dup_report.c](../src/app_dup_report.c) measures it over a real library |
| Presence for a file outside the collection | [model_index_duplicates.c](../src/model_index_duplicates.c) - `df_index_state_queue_update_presence` |
| Related items | [model_search.c](../src/model_search.c)'s `df_search_matcher_evaluate_related`, and [model_related.h](../src/model_related.h)'s bounded nearest-match sets it answers with |
| Persistence of the cached index | [model_db.c](../src/model_db.c), [model_db_pack.h](../src/model_db_pack.h) |

The three surfaces in [§7](#7-redundancy-one-relation-three-questions) apply the copy rules through three paths -
`df_index_state_update_predictions` for duplicate search, presence's pass beside it, and `df_dup_match` in
[model_index.h](../src/model_index.h) for related items - which share `df_same_picture_shape`,
`DF_MAX_DUPLICATE_PHASH_DISTANCE` and the capture-time crowd limits, `DF_MAX_SIMILAR_PICTURES_AT_ONE_CAPTURE_TIME` and
`DF_MAX_PHOTOS_SHARING_CAPTURE_TIME`. A change to the rules is made in all three.
