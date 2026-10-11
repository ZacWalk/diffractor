// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Item representation and selection: the index's records - each folder one immutable shared block holding its
// files and their metadata - and what Items shows, a listing of plain item records over those blocks, with its groups,
// order and selection; item sets, thumbnails' states, duplicates, presence and the item display information. The core
// types below are fixed by the port's design (the port guide's section 3.1) and every model and view module builds on
// them; the rest of the C++ model_items.h follows them.
//
// Ownership in one paragraph: the index queue is the only writer of folder blocks. It builds a new block from the old
// one and a batch of changes and publishes it in the folder's slot (model_index.h); a block is never written after it is
// published. A reader - the UI thread's listing, a search, the database, a worker - retains each block it reads from and
// releases it after, so a record or a metadata pointer taken from a block is good while the block is retained. A
// listing's df_item records copy what a view binds and point into the blocks the listing retains. An item set copies
// df_item records and retains their folders, so it may outlive the listing it was taken from and travel to a worker.

#ifndef DF_MODEL_ITEMS_H
#define DF_MODEL_ITEMS_H

#include "df_base.h"

#include "app_icons.h"
#include "app_text.h"
#include "crypto.h"
#include "files.h"
#include "model_dates.h"
#include "model_location.h"
#include "model_property.h"
#include "model_search.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Grouping and sorting ------------------------------------------------------------------------------------ */

/* Persisted as an integer: members are only ever appended. */
typedef enum df_group_by
{
	DF_GROUP_BY_FILE_TYPE,
	DF_GROUP_BY_SHUFFLE,
	DF_GROUP_BY_SIZE,
	DF_GROUP_BY_EXTENSION,
	DF_GROUP_BY_LOCATION,
	DF_GROUP_BY_RATING_LABEL,
	DF_GROUP_BY_DATE_CREATED,
	DF_GROUP_BY_DATE_MODIFIED,
	DF_GROUP_BY_CAMERA,
	DF_GROUP_BY_RESOLUTION,
	DF_GROUP_BY_ALBUM_SHOW,
	DF_GROUP_BY_PRESENCE,
	DF_GROUP_BY_FOLDER,
	DF_GROUP_BY_ASPECT_RATIO,
	/* Not a user choice: a related search always groups by how each item is related. */
	DF_GROUP_BY_RELATED,
	/* Appended rather than placed beside date_created: the order is persisted as an integer. */
	DF_GROUP_BY_DATE_ORIGINAL,
	/* A music or film collection's own tags, appended for the same reason. */
	DF_GROUP_BY_YEAR,
	DF_GROUP_BY_ARTIST,
	DF_GROUP_BY_GENRE
} df_group_by;

enum
{
	DF_GROUP_BY_COUNT = 19
};

/* The three orders whose headers are days. */
static inline bool df_is_date_group_order(df_group_by order)
{
	return order == DF_GROUP_BY_DATE_CREATED || order == DF_GROUP_BY_DATE_MODIFIED ||
	       order == DF_GROUP_BY_DATE_ORIGINAL;
}

typedef enum df_sort_by
{
	DF_SORT_BY_DEF,
	DF_SORT_BY_NAME,
	DF_SORT_BY_SIZE,
	DF_SORT_BY_DATE_MODIFIED,
	DF_SORT_BY_DATE_CREATED,
	DF_SORT_BY_DATE_ORIGINAL
} df_sort_by;

enum
{
	DF_SORT_BY_COUNT = 6
};

/* The value an older build understands, kept under the long-standing settings key (see the C++'s comment: an order
   added after a build is a number it cannot name). */
df_group_by df_group_order_older_builds_understand(df_group_by order);
df_sort_by df_sort_order_older_builds_understand(df_sort_by order);

/* Which of the two stored values to believe: the plain key is the only one an older build writes, so when it no longer
   matches what the stored extended order projects to, that build changed it and it is believed. Values out of range
   become DF_GROUP_BY_FILE_TYPE / DF_SORT_BY_DEF. */
df_group_by df_resolve_stored_group_order(uint32_t plain, uint32_t extended, bool has_extended);
df_sort_by df_resolve_stored_sort_order(uint32_t plain, uint32_t extended, bool has_extended);

typedef enum df_aspect_ratio_bucket
{
	DF_ASPECT_RATIO_BUCKET_SQUARE,
	DF_ASPECT_RATIO_BUCKET_FIVE_FOUR,
	DF_ASPECT_RATIO_BUCKET_FOUR_THREE,
	DF_ASPECT_RATIO_BUCKET_THREE_TWO,
	DF_ASPECT_RATIO_BUCKET_SIXTEEN_TEN,
	DF_ASPECT_RATIO_BUCKET_SIXTEEN_NINE,
	DF_ASPECT_RATIO_BUCKET_TWENTY_ONE_NINE,
	DF_ASPECT_RATIO_BUCKET_OTHER
} df_aspect_ratio_bucket;

typedef struct df_aspect_ratio_group
{
	df_aspect_ratio_bucket bucket;
	bool is_portrait;
} df_aspect_ratio_group;

df_aspect_ratio_group df_calc_aspect_ratio_group(ld_size dimensions);

typedef enum df_item_presence
{
	DF_ITEM_PRESENCE_THIS_IN = 1,
	DF_ITEM_PRESENCE_SIMILAR_IN = 2,
	DF_ITEM_PRESENCE_NEWER_IN = 3,
	DF_ITEM_PRESENCE_OLDER_IN = 4,
	DF_ITEM_PRESENCE_NOT_IN = 5,
	DF_ITEM_PRESENCE_UNKNOWN = 100
} df_item_presence;

/* The scale that fits dimensions into limit: covering it where zoom, else inside it. */
double df_calc_thumb_scale(ld_sizef dimensions, ld_sizef limit, bool zoom);

typedef enum df_item_group_display
{
	DF_ITEM_GROUP_DISPLAY_ICONS,
	DF_ITEM_GROUP_DISPLAY_DETAIL
} df_item_group_display;

/* A detail row's columns, in the order they are drawn across it. */
typedef enum df_detail_column
{
	DF_DETAIL_COLUMN_ICON,
	DF_DETAIL_COLUMN_TRACK, /* and its disc: "2:7" */
	DF_DETAIL_COLUMN_EPISODE,
	DF_DETAIL_COLUMN_YEAR,
	DF_DETAIL_COLUMN_TITLE,
	DF_DETAIL_COLUMN_FLAG,
	DF_DETAIL_COLUMN_PRESENCE,
	DF_DETAIL_COLUMN_SIDECARS,
	DF_DETAIL_COLUMN_ITEMS,
	DF_DETAIL_COLUMN_DURATION,
	DF_DETAIL_COLUMN_FILE_SIZE,
	DF_DETAIL_COLUMN_BITRATE,
	DF_DETAIL_COLUMN_INFO,
	DF_DETAIL_COLUMN_DIMENSIONS,
	DF_DETAIL_COLUMN_PIXEL_FORMAT,
	DF_DETAIL_COLUMN_AUDIO_SAMPLE_RATE,
	DF_DETAIL_COLUMN_CREATED,
	DF_DETAIL_COLUMN_MODIFIED
} df_detail_column;

enum
{
	DF_DETAIL_COLUMN_COUNT = 18
};

static inline uint32_t df_detail_column_bit(df_detail_column c)
{
	return UINT32_C(1) << c;
}

/* The kinds of item that each show columns of their own. */
typedef enum df_detail_type
{
	DF_DETAIL_TYPE_FOLDER,
	DF_DETAIL_TYPE_PHOTO,
	DF_DETAIL_TYPE_VIDEO,
	DF_DETAIL_TYPE_AUDIO,
	DF_DETAIL_TYPE_OTHER
} df_detail_type;

enum
{
	DF_DETAIL_TYPE_COUNT = 5
};

/* What the user has made of one detail group's headings for the session: the column its rows are sorted by (-1: the
   toolbar's order), and the widths dragged, in logical units, 0 where a column fits what it holds. */
typedef struct df_detail_group_choice
{
	int32_t sort_column;
	bool ascending;
	bool has_display;
	df_item_group_display display;
	double widths[DF_DETAIL_COLUMN_COUNT];
} df_detail_group_choice;

typedef enum df_item_online_status
{
	DF_ITEM_ONLINE_STATUS_DISK,
	DF_ITEM_ONLINE_STATUS_OFFLINE
} df_item_online_status;

/* ---- Thumbnails' progress (UI thread; see the C++'s long comment, kept in model_items.c) ---------------------- */

enum
{
	DF_THUMBNAIL_NONE = 0,
	DF_THUMBNAIL_DB_QUERY_PENDING = 1 << 0,
	DF_THUMBNAIL_LOADING = 1 << 1,
	DF_THUMBNAIL_LOAD_FAILED = 1 << 2,
	DF_THUMBNAIL_SHELL_PENDING = 1 << 3,
	DF_THUMBNAIL_SHELL_RETRY_PENDING = 1 << 4,
	DF_THUMBNAIL_STAGING_SURFACE = 1 << 5,
	DF_THUMBNAIL_STAGING_REQUESTED = 1 << 6,
	DF_THUMBNAIL_SURFACE_CACHED = 1 << 7,
	DF_THUMBNAIL_TEXTURE_IS_COVER_ART = 1 << 8,
	DF_THUMBNAIL_FADE_PENDING = 1 << 9,
	DF_THUMBNAIL_INVALIDATE_ON_STAGE = 1 << 10,
	DF_THUMBNAIL_TOOLTIP_ON_STAGE = 1 << 11,
	DF_THUMBNAIL_DB_QUERY_IN_FLIGHT = 1 << 12,
	/* Any claim that means another path already owns producing this thumbnail. */
	DF_THUMBNAIL_LOAD_BLOCKED = DF_THUMBNAIL_LOADING | DF_THUMBNAIL_LOAD_FAILED | DF_THUMBNAIL_SHELL_PENDING |
	                            DF_THUMBNAIL_DB_QUERY_PENDING | DF_THUMBNAIL_DB_QUERY_IN_FLIGHT,
	/* Cloud providers make a thumbnail some time after upload, so a generic icon is retried, this many times. */
	DF_MAX_SHELL_THUMBNAIL_RETRIES = 8
};

/* ---- Copies and duplicates ----------------------------------------------------------------------------------- */

/* How a copy claim was reached, strongest first (docs/collections.md section 7.1). */
typedef enum df_copy_grade
{
	DF_COPY_GRADE_NONE = 0,
	DF_COPY_GRADE_IDENTICAL = 1,
	DF_COPY_GRADE_SAME_FILE = 2,
	DF_COPY_GRADE_SAME_PICTURE = 3
} df_copy_grade;

/* Strongest wins: none is weakest, and among the rest the lowest value is the strongest evidence. */
static inline df_copy_grade df_strongest_copy_grade(df_copy_grade left, df_copy_grade right)
{
	if (left == DF_COPY_GRADE_NONE)
	{
		return right;
	}
	if (right == DF_COPY_GRADE_NONE)
	{
		return left;
	}
	return left < right ? left : right;
}

/* The copies the collection holds of a file: its set, the set's size, and how this one joined it. The C++ packed this
   into 64 bits for an atomic; a published block is immutable, so here it is plain. */
typedef struct df_duplicate_info
{
	uint32_t group;
	uint32_t count;
	uint8_t same_picture_crowded;
	uint8_t grade; /* df_copy_grade */
	uint8_t reserved[2];
} df_duplicate_info;

static inline bool df_duplicate_info_eq(df_duplicate_info a, df_duplicate_info b)
{
	return a.group == b.group && a.count == b.count && a.same_picture_crowded == b.same_picture_crowded &&
	       a.grade == b.grade;
}

typedef struct df_duplicate_info2
{
	df_duplicate_info info;
	int64_t group_modified; /* sys time; 0: none */
	bool group_has_modifications;
} df_duplicate_info2;

void df_duplicate_info2_record(df_duplicate_info2* self, int64_t modified, uint32_t dup_group);

/* index_item_flags */
enum
{
	DF_INDEX_ITEM_NONE = 0,
	DF_INDEX_ITEM_IS_READ_ONLY = 1 << 0,
	DF_INDEX_ITEM_IS_OFFLINE = 1 << 1,
	DF_INDEX_ITEM_IS_SIDECAR = 1 << 2
};

/* ---- The index's records ------------------------------------------------------------------------------------- */

/* A file the index knows, inside its folder's block. Plain data: copy it by value. */
typedef struct df_index_file
{
	df_item_metadata metadata;    /* meaningful where has_metadata */
	df_file_type_ref ft;          /* files.h's static descriptor; never null once scanned */
	uint64_t size;                /* bytes */
	int64_t file_created;         /* sys time, UTC; 0: unknown */
	int64_t file_modified;        /* sys time, UTC */
	int64_t metadata_scanned;     /* sys time, UTC: when the metadata was read; 0: never */
	df_duplicate_info duplicates; /* its set of copies */
	uint32_t exact_duplicate_group;
	uint32_t crc32c; /* 0: not computed */
	uint32_t flags;  /* DF_INDEX_ITEM_* */
	df_search_presence_mask search_presence;
	df_interned name;
	df_interned phash; /* where has_phash, the picture's four quarter turns: df_index_file_phash reads them */
	bool has_metadata;
	bool has_phash; /* a set whose first entry is DF_PHASH_DECLINED means hashed and refused */
} df_index_file;

/* The file's four hashes, all 0 where it has none. */
df_phash_rotations df_index_file_phash(const df_index_file* file);

/* Gives the file its hashes: has_phash is set. */
void df_index_file_set_phash(df_index_file* file, df_phash_rotations hashes);
void df_index_file_clear_phash(df_index_file* file);

/* What C++'s index_file_item::created() answered: the metadata's best date where it has one, else the file's creation
   converted to local time - a wall clock, compared with df_item's media_created. 0: none. */
int64_t df_index_file_created(const df_index_file* file);

/* A folder the index knows, with its files: one immutable df_shared block, the arrays inside it. */
typedef struct df_index_folder
{
	df_shared shared; /* kind DF_SHARED_INDEX_FOLDER */
	dd_string path;   /* interned: the folder's full path, as the index keys it */
	dd_string name;   /* interned: its last part */
	dd_string volume; /* interned */
	int64_t created;  /* sys time, UTC */
	int64_t modified;
	uint64_t content_revision; /* rises with each block published for this folder */
	uint64_t search_revision;  /* unique within the folder table; preserved by non-searchable updates */
	df_search_presence_mask search_presence_summary; /* the OR of its files' masks */
	bool is_in_collection;
	bool is_excluded;
	bool is_read_only;
	bool can_recurse;
	size_t file_count;
	const df_index_file* files; /* file_count records in this block, sorted by name as txt_icmp orders them */
	size_t child_count;
	const dd_string* children; /* child_count interned names of its child folders, in this block, sorted likewise */
} df_index_folder;

/* A new folder block with room for file_count files and child_count child names, every field zero, refs 1: its maker
   fills it - path, name, files, children - before it publishes it, and never after. The arrays are writable through
   the two accessors below until then. Null when refused. Any thread. */
df_index_folder* df_index_folder_make(size_t file_count, size_t child_count);
df_index_file* df_index_folder_files_to_fill(df_index_folder* folder);
dd_string* df_index_folder_children_to_fill(df_index_folder* folder);

/* A new block copied from folder - every field, file and child - with room for file_count files and child_count
   children (at least the source's), refs 1, the revisions as the source's: the start of the next version. */
df_index_folder* df_index_folder_clone(const df_index_folder* folder, size_t file_count, size_t child_count);

const df_index_folder* df_index_folder_retain(const df_index_folder* folder);
void df_index_folder_release(const df_index_folder* folder);

/* The file named name (txt_icmp), or null. Binary search: the files are sorted. */
const df_index_file* df_index_folder_find_file(const df_index_folder* folder, dd_string name);

/* The index of the file named name, or SIZE_MAX. */
size_t df_index_folder_file_index(const df_index_folder* folder, dd_string name);

/* Whether the folder has a child named name. */
bool df_index_folder_has_child(const df_index_folder* folder, dd_string name);

/* ---- What Items shows: item records and the listing ---------------------------------------------------------- */

/* df_item.flags */
enum
{
	DF_ITEM_FOLDER = 1 << 0, /* a folder: file is null */
	DF_ITEM_READ_ONLY = 1 << 1,
	DF_ITEM_ERROR = 1 << 2,               /* an operation failed on it: drawn as an error */
	DF_ITEM_VISIBLE = 1 << 3,             /* its tile shows, or is within half a page of showing */
	DF_ITEM_LAYOUT_ASPECT_KNOWN = 1 << 4, /* width and height are its picture's, not a guess */
	DF_ITEM_ALT_BACKGROUND = 1 << 5,
	DF_ITEM_RETAIN_THUMBNAIL_ON_MODIFY = 1 << 6,
	DF_ITEM_MEDIA_POSITION_CHANGED = 1 << 7,
	DF_ITEM_LINK = 1 << 8,          /* a shortcut (.lnk) */
	DF_ITEM_IN_COLLECTION = 1 << 9, /* its folder is in the collection */
	DF_ITEM_HAS_THUMBNAIL = 1 << 10,
	DF_ITEM_HAS_COVER_ART = 1 << 11
};

/* One record of what Items shows - what C++'s item_element was, without the drawing, which libdesktop's tiles do from
   these fields. Plain data, copied by value into item sets. folder is retained by whatever holds the record (the
   listing, an item set); file points into folder's block. The UI thread writes a listing's records; an item set's
   copies are snapshots, and a change to an item is made to the listing's record, found by key. */
typedef struct df_item
{
	uint64_t key; /* the item's identity, from its path by the file system's rule (df_item_key); never 0 */
	const df_index_folder* folder; /* the folder block it was read from: for a folder item, its own block */
	const df_index_file* file;     /* its record in folder; null for a folder item */
	dd_string name;                /* interned: the file or folder name */
	dd_string title;               /* interned: what a tile is titled - the caption (populate_info's) */
	df_file_type_ref ft;
	uint64_t size;
	int64_t file_created;  /* sys time, UTC */
	int64_t modified;      /* sys time, UTC */
	int64_t media_created; /* the wall clock the item was taken or made: metadata, else the file's, as local time */
	int64_t thumbnail_timestamp;
	uint64_t thumbnail_request_generation;
	uint64_t thumbnail_load_generation;
	uint64_t total_count; /* a folder's items */
	double media_position;
	int64_t duration_ms; /* for UI_TYPE_DURATION */
	uint32_t width;      /* its picture's width and height as laid out (UI_TYPE_WH32, width first) */
	uint32_t height;
	uint32_t layout_width; /* aspect-known, orientation-adjusted dimensions bound to UI_USE_ASPECT */
	uint32_t layout_height;
	uint32_t gallery_color;
	uint32_t type_icon;       /* its details row's icon */
	uint32_t flags;           /* DF_ITEM_* */
	uint32_t thumbnail_state; /* DF_THUMBNAIL_* */
	uint32_t shell_retry_count;
	uint32_t crc32c;
	df_duplicate_info duplicates;
	int32_t random; /* the shuffle order's */
	int32_t rating;
	uint8_t presence;      /* df_item_presence */
	uint8_t online_status; /* df_item_online_status */
	uint8_t orientation;   /* the layout's dd_orientation */
	uint8_t ui_state;      /* libdesktop's collections' own byte (UI_USE_STATE: UI_ITEM_*) */
} df_item;

/* The key of the item at path, the identity two spellings of one file share on this system (case aside on Windows, not
   on Linux, as sys_path_key decides): never 0. Any thread. */
uint64_t df_item_key(dd_string path);

/* The item's full path - its folder's path and its name - written into out and returned as a view of it; a folder
   item's is its folder's path. Empty where out cannot hold it. */
dd_string df_item_path(const df_item* item, dd_slice_u8 out);

/* The item's metadata, or null where its file has none (or it is a folder). Valid while its folder is retained. */
static inline const df_item_metadata* df_item_metadata_of(const df_item* item)
{
	return item->file != NULL && item->file->has_metadata ? &item->file->metadata : NULL;
}

static inline bool df_item_is_folder(const df_item* item)
{
	return (item->flags & DF_ITEM_FOLDER) != 0;
}

/* A group's identity and order: what C++'s group_key was. */
typedef struct df_group_key
{
	uint32_t type; /* df_group_key_type (files.h) */
	df_prop_id text1_prop_type;
	df_icon icon;
	df_file_group_ref group;
	int32_t order1;
	int32_t order2;
	int32_t order3;
	dd_string text1; /* interned */
	dd_string text2;
	dd_string text3;
} df_group_key;

/* C++'s group_key::operator<, as a comparison: negative, 0 or positive. */
int32_t df_group_key_cmp(const df_group_key* a, const df_group_key* b);

/* A group of the listing: a run of its order under one heading - what C++'s item_group was, without the drawing; the
   view makes a ui_section of each. */
typedef struct df_item_group
{
	df_group_key key;
	uint32_t first; /* positions in the listing's order: the group holds order[first] to order[first + count - 1] */
	uint32_t count;
	uint32_t display;    /* df_item_group_display */
	uint32_t sort_order; /* df_sort_by */
	uint32_t icon;       /* df_icon */
	bool show_folder;
	bool collapsed;
	dd_string title;       /* interned: the heading */
	dd_string scroll_text; /* interned: what the scroll bar's tooltip says while it is over the group */
	int32_t scroll_tooltip_rating;
} df_item_group;

/* What Items shows - the current folder or search result: item records over the folder blocks it retains, the order
   they show in and the groups over that order. Owned and written by the UI thread; bound in place to the tiles
   (ui_bind), so its arrays do not change while bound except through the listing's functions, which the view follows
   with a new binding. Freed whole by df_listing_free. */
typedef struct df_listing
{
	df_array items;      /* df_item */
	df_hash by_key;      /* key -> index in items */
	df_array folders;    /* const df_index_folder*: each retained once by the listing */
	df_array order;      /* uint32_t indexes into items: what shows, in the order it shows */
	df_array groups;     /* df_item_group over order, in turn, covering it */
	uint64_t generation; /* rises with every rebuild: what posted work compares to drop stale results */
} df_listing;

void df_listing_init(df_listing* listing);

/* Releases the folders and frees the arrays: the listing is empty again. */
void df_listing_free(df_listing* listing);

/* Empties the listing - releasing its folders - and raises its generation, keeping the arrays' memory. */
void df_listing_clear(df_listing* listing);

/* Adds a record for item to the listing, retaining item->folder for it unless the listing holds it already. Answers the
   listing's own copy, or null when refused (the listing unchanged). A key the listing has already is not added again:
   its existing record is answered. Pointers into the listing's records are good until the next add. */
df_item* df_listing_add(df_listing* listing, const df_item* item);

/* The record of key, or null. */
df_item* df_listing_find(const df_listing* listing, uint64_t key);

/* The record at a position of the order, or null past it. */
df_item* df_listing_at_order(const df_listing* listing, size_t position);

/* Retains folder in listing->folders if not already held. Leaves the listing unchanged on failure. */
dd_status df_listing_retain_folder(df_listing* listing, const df_index_folder* folder);

static inline size_t df_listing_count(const df_listing* listing)
{
	return listing->items.count;
}

/* ---- Item sets ----------------------------------------------------------------------------------------------- */

/* A set of items - a selection, a command's target, a task's items: copies of their records, each one's folder
   retained by the set, so the set is good after the listing changes and may be handed to a worker (which then owns
   it and frees it). Freed whole by df_item_set_free. One thread at a time. */
typedef struct df_item_set
{
	df_array items; /* df_item */
} df_item_set;

void df_item_set_init(df_item_set* set);
/* Copies item into the set, retaining its folder. DD_NO_MEMORY, the set unchanged, when refused. */
dd_status df_item_set_add(df_item_set* set, const df_item* item);
/* Appends copies of other's items. */
dd_status df_item_set_append(df_item_set* set, const df_item_set* other);
/* Makes dst a copy of src (dst initialised; what it held is released). */
dd_status df_item_set_copy(df_item_set* dst, const df_item_set* src);
/* Releases every item's folder and empties the set, keeping its memory. */
void df_item_set_clear(df_item_set* set);
/* Releases and frees: the set is empty again. */
void df_item_set_free(df_item_set* set);

static inline size_t df_item_set_count(const df_item_set* set)
{
	return set->items.count;
}

static inline bool df_item_set_is_empty(const df_item_set* set)
{
	return set->items.count == 0;
}

static inline const df_item* df_item_set_at(const df_item_set* set, size_t index)
{
	return (const df_item*)df_array_at(&set->items, index);
}

/* Whether the two sets hold the same items, by key, in the same order. */
bool df_item_set_eq(const df_item_set* a, const df_item_set* b);

/* ---- The rest of the module ---------------------------------------------------------------------------------- */

struct df_index_state;
struct df_location_cache;

/* ---- Collection roots (parse_more_folders) ------------------------------------------------------------------- */

typedef struct df_index_roots
{
	df_array folders;           /* dd_string (interned) */
	df_array files;             /* dd_string (interned) */
	df_array excludes;          /* dd_string (interned) */
	df_array exclude_wildcards; /* dd_string (interned) */
} df_index_roots;

void df_index_roots_init(df_index_roots* r);
void df_index_roots_free(df_index_roots* r);

/* Parses collection.more_folders into result, resolving volume labels against drives_block (a SYS_DRIVES_MAGIC block
   from sys_drives_scan, or NULL when none). */

/* ---- The columns details lists show -------------------------------------------------------------------------- */

df_detail_type df_item_detail_type(const df_item* item);

/* Each type of item has default columns, and df_setting()->detail_columns holds what the user changed from them. types
   is a set of 1 << df_detail_type, and a set of columns is made of df_detail_column_bit. UI thread. */

/* The columns any of types shows. Title always is one. */
uint32_t df_shown_detail_columns(uint32_t types);
/* Shows or hides c for each of types. Icon and title cannot be hidden. */
void df_show_detail_column(uint32_t types, df_detail_column c, bool shown);
void df_reset_detail_columns(uint32_t types);
/* Takes the names an earlier version hid from every type as df_setting()->detail_columns. */
void df_import_hidden_detail_columns(dd_string hidden);

/* ---- Index file & folder search-presence helpers ------------------------------------------------------------- */

static inline df_item_online_status df_index_file_calc_online_status(const df_index_file* file)
{
	return (file->flags & DF_INDEX_ITEM_IS_OFFLINE) != 0 ? DF_ITEM_ONLINE_STATUS_OFFLINE : DF_ITEM_ONLINE_STATUS_DISK;
}

/* Recomputes file->search_presence from its type, metadata and duplicate count. Writer thread, before publishing. */
void df_index_file_calc_search_presence(df_index_file* file);

/* Recomputes folder->search_presence_summary as the OR of its files' masks. Writer thread, before publishing. */
void df_index_folder_reset_search_presence(df_index_folder* folder);

/* ---- Picture hash helpers ------------------------------------------------------------------------------------ */

static inline uint64_t df_phash_stored(df_phash_rotations rotations)
{
	return rotations.h[0];
}

static inline bool df_phash_rotations_usable(df_phash_rotations rotations)
{
	return df_phash_is_usable(rotations.h[0]);
}

/* ---- Count and size, histograms, date counts and heat maps --------------------------------------------------- */

typedef struct df_count_and_size
{
	uint64_t count;
	uint64_t size;
} df_count_and_size;

enum
{
	DF_HEAT_MAP_WIDTH = 256,
	DF_HEAT_MAP_HEIGHT = 128
};

typedef struct df_location_heat_map
{
	uint32_t coordinates[DF_HEAT_MAP_WIDTH * DF_HEAT_MAP_HEIGHT];
} df_location_heat_map;

ld_point df_location_heat_map_calc_loc(df_gps coord);

typedef struct df_date_counts
{
	int32_t modified;
	int32_t created;
} df_date_counts;

uint8_t df_thumbnail_representative_rank(const df_index_file* file, const df_item_metadata* metadata);
bool df_should_replace_thumbnail_representative(dd_string candidate, uint8_t candidate_rank, dd_string current,
                                                uint8_t current_rank);

enum
{
	/* Maximum number of years the sidebar history chart can hold. */
	DF_MAX_HISTORY_YEARS = 100,
	/* Minimum history offered even for a recent or empty collection. */
	DF_HISTORY_WINDOW_YEARS = 8,
	/* Share of the collection the range must still hold once its oldest years are trimmed. */
	DF_HISTORY_COVERAGE_PERCENT = 99,
	/* An empty stretch at least this long, with no more than history_island_percent beyond it, is the edge. */
	DF_HISTORY_GAP_YEARS = 6,
	DF_HISTORY_ISLAND_PERCENT = 5
};

typedef struct df_history_range
{
	int32_t first_year;
	int32_t last_year;
} df_history_range;

static inline int32_t df_history_range_year_count(df_history_range r)
{
	return r.last_year - r.first_year + 1;
}

static inline bool df_history_range_contains(df_history_range r, int32_t year)
{
	return year >= r.first_year && year <= r.last_year;
}

df_history_range df_history_range_from_start_year(int32_t start_year, int32_t current_year);

typedef struct df_date_histogram
{
	df_date_counts dates[12 * DF_MAX_HISTORY_YEARS];
	dd_string representative_paths[12 * DF_MAX_HISTORY_YEARS];
	uint8_t representative_ranks[12 * DF_MAX_HISTORY_YEARS];
} df_date_histogram;

void df_date_histogram_record_representative(df_date_histogram* h, size_t index, const df_index_file* file,
                                             dd_string path);
df_history_range df_history_auto_range(const df_date_histogram* dates, int32_t current_year);

typedef struct df_file_group_histogram
{
	df_count_and_size counts[DF_FILE_GROUP_MAX_COUNT];
	dd_string representative_path; /* interned */
	uint8_t representative_rank;
} df_file_group_histogram;

df_count_and_size df_file_group_histogram_total_items(const df_file_group_histogram* h);
df_count_and_size df_file_group_histogram_total_folders(const df_file_group_histogram* h);
df_icon df_file_group_histogram_icon(const df_file_group_histogram* h);
void df_file_group_histogram_record_folder(df_file_group_histogram* h);
void df_file_group_histogram_record_file(df_file_group_histogram* h, const df_index_file* file, dd_string path,
                                         uint8_t rank);
void df_file_group_histogram_record_type(df_file_group_histogram* h, df_file_type_ref ft, uint64_t size);
void df_file_group_histogram_add(df_file_group_histogram* dst, const df_file_group_histogram* src);
bool df_file_group_histogram_eq(const df_file_group_histogram* a, const df_file_group_histogram* b);

/* ---- Item display info --------------------------------------------------------------------------------------- */

typedef struct df_item_display_info
{
	char info[DF_LINE_CAP];

	dd_string name;         /* interned */
	dd_string title;        /* interned */
	dd_string caption;      /* interned */
	dd_string episode;      /* interned */
	dd_string folder;       /* interned */
	dd_string label;        /* interned */
	dd_string bitrate;      /* interned */
	dd_string pixel_format; /* interned */

	df_icon icon;

	int32_t rating;
	int32_t duplicates;
	int32_t sidecars;
	int32_t disk;
	int32_t track;
	int32_t year;
	int32_t duration;
	int32_t items;

	ld_size dimensions;
	uint16_t audio_channels;
	uint32_t audio_sample_rate;
	uint16_t audio_sample_type;

	uint64_t size;
	int64_t created;      /* local wall clock */
	int64_t file_created; /* local wall clock */
	int64_t modified;     /* local wall clock */

	df_item_online_status online_status;
	bool title_is_heading;
	df_item_presence presence;
} df_item_display_info;

static inline bool df_can_show_duplicates(const df_item_display_info* info)
{
	return info->presence != DF_ITEM_PRESENCE_UNKNOWN && info->duplicates > 1;
}

df_item_display_info df_item_populate_info(const df_item* item);

/* ---- df_item data, update, layout dims, thumbnail state and mutations ---------------------------------------- */

/* Initialises *item to a record of no file yet, with the defaults every new record starts from: its thumbnail still to
   be asked of the database, its presence unknown, offline until a file says otherwise, and its shuffle place drawn. */
void df_item_init_blank(df_item* item, uint64_t key);

/* Initialises *item for a file in folder (caller retains folder or inserts into listing/set). */
void df_item_init_file(df_item* item, const df_index_folder* folder, const df_index_file* file);

/* Initialises *item for a folder block. */
void df_item_init_folder(df_item* item, const df_index_folder* folder);

/* Updates *item from a newly published folder/file record. Returns true if any layout-relevant field changed. */
bool df_item_update(df_item* item, const df_index_folder* folder, const df_index_file* file);

/* Updates a folder item's block and recursive totals. */
void df_item_update_folder(df_item* item, const df_index_folder* folder, uint64_t total_count, uint64_t total_size);

/* Recomputes width, height, orientation and DF_ITEM_LAYOUT_ASPECT_KNOWN from cover_art, metadata, or thumbnail
   (either image pointer may be NULL). */
void df_item_refresh_layout_dims(df_item* item, const df_image* cover_art, const df_image* thumbnail);

/* Copies onto item, a snapshot about to replace the listing's record, what Items learned of the file since the snapshot
   was taken: its tile state, thumbnail state and generations, presence, duplicates, a changed media position, and the
   picture's dimensions where the snapshot knows none. Scalars only: item keeps its own folder and file. */
void df_item_carry_runtime_state(df_item* item, const df_item* prev);

dd_string df_item_extension(const df_item* item);
bool df_item_is_media(const df_item* item);
bool df_item_is_link(const df_item* item);
bool df_item_has_title(const df_item* item);
dd_string df_item_title(const df_item* item);
int32_t df_item_rating(const df_item* item);
dd_string df_item_label(const df_item* item);
bool df_item_has_gps(const df_item* item);
bool df_item_has_explore_place_or_time(const df_item* item);
int64_t df_item_calc_media_created(const df_item* item);
int64_t df_item_file_or_metadata_created(const df_item* item);
dd_string df_item_sidecars(const df_item* item);
dd_string df_item_xmp(const df_item* item);
size_t df_item_sidecars_count(const df_item* item);
bool df_item_is_read_only(const df_item* item);
bool df_item_is_in_collection(const df_item* item);
df_item_online_status df_item_online_status_of(const df_item* item);
dd_string df_item_base_name(const df_item* item);
df_search df_item_containing(const df_item* item);

/* Mutations over a listing's df_item record (UI thread). */
static inline bool df_item_is_selected(const df_item* item)
{
	return (item->ui_state & 0x01u) != 0; /* UI_ITEM_SELECTED */
}

void df_item_select(df_item* item, bool selected);
void df_item_invert_selection(df_item* item);

static inline bool df_item_is_error(const df_item* item)
{
	return (item->flags & DF_ITEM_ERROR) != 0;
}

void df_item_set_error(df_item* item, bool error);
void df_item_set_presence(df_item* item, df_item_presence presence);
void df_item_set_random(df_item* item, int32_t random);
void df_item_set_media_position(df_item* item, double pos);
void df_item_set_visible(df_item* item, bool visible);
void df_item_retain_thumbnail_across_next_write(df_item* item);
void df_item_set_thumbnail_state(df_item* item, uint32_t mask, bool on);

bool df_item_should_load_thumbnail(const df_item* item, bool has_thumb);
bool df_item_should_load_shell_thumbnail(const df_item* item, bool has_thumb);
void df_item_set_shell_thumbnail_retry_pending(df_item* item, bool v, bool counted);
uint64_t df_item_begin_thumbnail_load(df_item* item);
uint64_t df_item_begin_thumbnail_request(df_item* item);
uint64_t df_item_begin_db_thumbnail_query(df_item* item);
void df_item_set_db_thumbnail_query_in_flight(df_item* item, bool v);
bool df_item_is_current_thumbnail_request(const df_item* item, uint64_t generation);
bool df_item_is_current_thumbnail_load(const df_item* item, uint64_t generation);

/* Renames item (and its sidecars) on disk to new_name, updating *item and notifying index. UI thread. */
df_file_op_result df_item_rename(df_item* item, struct df_index_state* index, dd_string new_name);

/* ---- Unique items over a listing ----------------------------------------------------------------------------- */

typedef struct df_unique_items
{
	df_hash by_key; /* item->key -> index in listing */
} df_unique_items;

void df_unique_items_init(df_unique_items* u);
void df_unique_items_free(df_unique_items* u);
void df_unique_items_clear(df_unique_items* u);
dd_status df_unique_items_append_listing(df_unique_items* u, const df_listing* listing);
dd_status df_unique_items_append_set(df_unique_items* u, const df_item_set* set, const df_listing* listing);
df_item* df_unique_items_find(const df_unique_items* u, const df_listing* listing, uint64_t key);

/* ---- Process validation -------------------------------------------------------------------------------------- */

typedef enum df_process_items_type
{
	DF_PROCESS_PHOTOS_ONLY = 0,
	DF_PROCESS_CAN_SAVE_PIXELS,
	DF_PROCESS_CAN_SAVE_METADATA,
	DF_PROCESS_LOCAL_FILE,
	DF_PROCESS_LOCAL_FILE_OR_FOLDER
} df_process_items_type;

typedef enum df_process_result_code
{
	DF_PROCESS_RESULT_OK = 0,
	DF_PROCESS_RESULT_NOTHING_SELECTED,
	DF_PROCESS_RESULT_CLOUD_ITEM,
	DF_PROCESS_RESULT_READ_ONLY,
	DF_PROCESS_RESULT_NOT_PHOTO,
	DF_PROCESS_RESULT_CANNOT_EMBED_XMP,
	DF_PROCESS_RESULT_CANNOT_SAVE_PIXELS,
	DF_PROCESS_RESULT_CANNOT_EDIT,
	DF_PROCESS_RESULT_FOLDER
} df_process_result_code;

typedef struct df_process_result
{
	df_process_result_code code;
	size_t items_count;
	dd_string first_file_name; /* interned */
	char first_file_extension[DF_SHORT_TEXT_CAP];
} df_process_result;

void df_process_result_record_error(df_process_result* r, const df_item* item, df_process_result_code result_code,
                                    bool mark_errors, df_listing* listing_to_mark);
dd_string df_process_result_to_string(const df_process_result* r, dd_slice_u8 out);

static inline bool df_process_result_fail(const df_process_result* r)
{
	return r->code != DF_PROCESS_RESULT_OK;
}

static inline bool df_process_result_success(const df_process_result* r)
{
	return r->code == DF_PROCESS_RESULT_OK;
}

/* ---- Item set info and methods ------------------------------------------------------------------------------- */

typedef struct df_item_set_info
{
	int32_t duplicates;
	int32_t sidecars;
	int32_t untagged;
	int32_t unlocated;
	int32_t unrated;
	int32_t uncredited;
	int32_t rejected;
} df_item_set_info;

void df_item_set_shuffle(df_item_set* set);
bool df_item_set_has_errors(const df_item_set* set);
bool df_item_set_single_file_extension(const df_item_set* set);
df_file_group_histogram df_item_set_summary(const df_item_set* set);
df_item_set_info df_item_set_get_info(const df_item_set* set);
bool df_item_set_has_folders(const df_item_set* set);
df_file_type_ref df_item_set_group_file_type(const df_item_set* set);
df_process_result df_item_set_can_process(const df_item_set* set, df_process_items_type file_types, bool mark_errors,
                                          df_listing* listing_to_mark);
dd_status df_item_set_selected(const df_item_set* set, df_item_set* out);
dd_string df_item_set_first_name(const df_item_set* set);
const df_item* df_item_set_find_name(const df_item_set* set, dd_string name);
const df_item* df_item_set_find_key(const df_item_set* set, uint64_t key);
const df_item* df_item_set_find_path(const df_item_set* set, dd_string path);
uint64_t df_item_set_file_size(const df_item_set* set);
bool df_item_set_contains_key(const df_item_set* set, uint64_t key);
dd_status df_item_set_folder_paths(const df_item_set* set, df_array* out_paths);
dd_status df_item_set_file_paths(const df_item_set* set, bool include_sidecars, df_array* out_paths);
dd_status df_item_set_ids(const df_item_set* set, df_array* out_folders, df_array* out_files);

/* ---- Group keys, group sorting and scroll info --------------------------------------------------------------- */

uint32_t df_local_today_days(void);
df_group_key df_date_group_key(int64_t when, uint32_t today);

/* Computes item's group key under group_order (today from df_local_today_days(); locations may be NULL). */
df_group_key df_item_group_key(const df_item* item, df_group_by group_order, uint32_t today,
                               struct df_location_cache* locations, df_search_result_type search_result_type);

/* Sorts the run listing->order[group->first .. group->first + group->count - 1] and updates DF_ITEM_ALT_BACKGROUND
   and group->show_folder. choice may be NULL. UI thread. */
dd_status df_item_group_sort(df_listing* listing, size_t group_index, df_group_by group_mode, df_sort_by sort_order,
                             bool group_by_dups, bool has_related, const df_detail_group_choice* choice);

/* Updates group->scroll_text (interned) and group->icon for order. */
void df_item_group_update_scroll_info(df_item_group* group, const df_listing* listing, df_group_by order);

/* ---- Copies elsewhere ---------------------------------------------------------------------------------------- */

typedef struct df_copies_elsewhere
{
	uint32_t here;
	uint32_t total;
} df_copies_elsewhere;

df_copies_elsewhere df_count_copies_elsewhere(const df_item_set* items);
df_search df_copies_elsewhere_search(dd_string folder);

/* ---- Presence and summary text formatting -------------------------------------------------------------------- */

dd_string df_item_presence_text(df_item_presence v, bool long_text);

dd_string df_format_items_totals(const df_file_group_histogram* summary, bool is_init_complete, dd_slice_u8 out);
dd_string df_format_items_summary(df_group_by grouping, df_sort_by order, const df_file_group_histogram* summary,
                                  bool is_init_complete, dd_slice_u8 out);
dd_string df_format_selection_summary(const df_item_set* selected, dd_slice_u8 out);

/* ---- Weighted string and folder counts ----------------------------------------------------------------------- */

typedef struct df_string_count
{
	dd_string text;
	int32_t count;
} df_string_count;

typedef struct df_folder_count
{
	dd_string folder;
	int32_t count;
} df_folder_count;

const df_item* df_listing_find_by_name(const df_listing* listing, dd_string name);

typedef struct df_item_row_column_metrics
{
	int32_t extent;
	int32_t width;
	double val_min;
	double val_max;
} df_item_row_column_metrics;

typedef struct df_item_row_draw_info
{
	df_item_row_column_metrics title;
	df_item_row_column_metrics file_size;
	df_item_row_column_metrics presence;
} df_item_row_draw_info;

void df_item_row_draw_info_clear_for_layout(df_item_row_draw_info* info);

dd_status df_listing_rebuild(df_listing* listing, const df_item_set* items, df_group_by group_order,
                             df_sort_by sort_order, const df_search* search, const df_array* detail_choices);
const df_encoded_image* df_item_thumbnail(const df_item* item);
const df_image* df_item_thumbnail_surface(const df_item* item);

void df_item_set_thumbnail(df_item* item, const df_encoded_image* thumbnail, const df_encoded_image* cover_art,
                           int64_t timestamp);
bool df_item_adopt_thumbnail_surface(df_item* item, const df_image* surface);
struct draw_textures;
void df_item_clear_cached_surface(df_item* item, struct draw_textures* textures);
/* Decodes the item's thumbnail on a worker. The result lands by key: every live copy of the item - in a registered
   listing, or lent by a test - is updated, and nothing else, so the caller's item need not outlive the decode. */
void df_item_stage_thumbnail_surface(df_item* item, bool invalidate_on_complete);

/* What a tile draws: its cover art's surface, else its thumbnail's. The version changes whenever the surface does, so
   a texture made from one version is never drawn for another. The surface is lent for the paint that asks. */
typedef struct df_tile_surface
{
	const df_image* surface;
	uint64_t version;
	bool needs_stage; /* the images have no surface yet, and none is coming */
	bool staging;     /* a decode of the images is on its way */
} df_tile_surface;

df_tile_surface df_item_tile_surface(const df_item* item);
/* As df_item_tile_surface, but stages a decode the tile needs, and asks a decode on its way to repaint on landing. */
df_tile_surface df_item_request_tile_surface(df_item* item);

/* What a trim keeps whatever the budget: the window of listing->order a view shows, and the items the display shows.
   A display key of 0 keeps nothing. */
typedef struct df_thumb_keep
{
	const df_listing* listing;
	size_t first; /* positions in listing->order */
	size_t count;
	uint64_t display_keys[2];
} df_thumb_keep;

/* Bounds the thumbnail store, and returns the bytes it let go. Surfaces more than a window's length from the window
   are released, and images once the nearer ones fill three quarters of budget_bytes; an entry no live copy needs is
   removed. A copy that is shown, selected, a folder, or waiting on a load or a decode keeps everything. A copy whose
   images go loses its HAS flags and asks the database again when it is next shown. Entry pointers do not survive it.
   UI thread. */
size_t df_item_trim_thumbnails(const df_thumb_keep* keep, size_t budget_bytes);
/* True when the store's images exceed budget_bytes and have grown by a quarter of it since the last trim. */
bool df_item_thumbnails_need_trim(size_t budget_bytes);
size_t df_item_thumbnail_bytes(void);
size_t df_item_thumbnail_surface_bytes(void);
size_t df_item_thumbnail_entry_count(void);
void df_item_clear_thumb_cache_for_tests(void);
/* Finds a live item and, optionally, the registered listing that owns it. */
df_item* df_listings_find_any(uint64_t key, df_listing** out_listing);
/* Lend items that live outside every listing, as live items: what a test lends stays lent until it lends again or
   the runner withdraws it when the test returns. At most eight items; a set is searched before them. */
void df_items_set_live_for_test(df_item* const* items, size_t count);
void df_items_set_live_set_for_test(df_item_set* set);
df_item* df_items_find_live_for_test(uint64_t key, bool* out_in_set);
void df_set_rename_recovery_report_for_test(void (*fn)(dd_string message));
void df_items_set_after_move_for_test(void (*fn)(dd_string source, dd_string destination));
void df_item_set_duplicates(df_item* item, df_duplicate_info duplicates);
void df_item_group_scroll_tooltip(const df_item_group* group, const df_listing* listing, df_item* item);

#ifdef __cplusplus
}
#endif

#endif
