// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Database property serialization: public metadata and opaque, database-only cache values.

#ifndef DF_MODEL_DB_PACK_H
#define DF_MODEL_DB_PACK_H

#include "df_base.h"
#include "model_dates.h"
#include "model_property.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_METADATA_PACKER_VERSION = 1,
	DF_DATE_PACK_VERSION = 2,
	DF_DATE_PACK_GROUP_STRIDE = 18, /* uint64 sources, int64 value, int16 offset */
	DF_DATE_PACK_TRAILER_LEN = 8,   /* uint64 overflow */
	DF_DATE_PACK_HEADER_LEN = 4
};

/* Packs item metadata and opaque cache properties into a versioned binary blob.
   Single-threaded per packer instance; caller frees with df_metadata_packer_free. */
typedef struct df_metadata_packer
{
	df_array data; /* uint8_t */
} df_metadata_packer;

/* Initializes self and writes the 2-byte header. Writes self. */
dd_status df_metadata_packer_init(df_metadata_packer* self);

/* Frees the packer's buffer. Writes self. */
void df_metadata_packer_free(df_metadata_packer* self);

/* Clears data and writes the 2-byte version header. Writes self. */
dd_status df_metadata_packer_reset_to_header(df_metadata_packer* self);

/* View over the packed bytes; valid until the next write/reset/free. Reads self. */
static inline dd_view_u8 df_metadata_packer_cdata(const df_metadata_packer* self)
{
	return df_array_bytes(&self->data);
}

static inline size_t df_metadata_packer_size(const df_metadata_packer* self)
{
	return self->data.count;
}

dd_status df_metadata_packer_write_prop_id(df_metadata_packer* self, uint16_t id);
dd_status df_metadata_packer_write_len(df_metadata_packer* self, size_t val_len);
dd_status df_metadata_packer_write_blob(df_metadata_packer* self, uint16_t id, dd_view_u8 value);
dd_status df_metadata_packer_write_u8(df_metadata_packer* self, uint16_t id, uint8_t v);
dd_status df_metadata_packer_write_u16(df_metadata_packer* self, uint16_t id, uint16_t v);
dd_status df_metadata_packer_write_i16(df_metadata_packer* self, uint16_t id, int16_t v);
dd_status df_metadata_packer_write_u32(df_metadata_packer* self, uint16_t id, uint32_t v);
dd_status df_metadata_packer_write_i64(df_metadata_packer* self, uint16_t id, int64_t v);
dd_status df_metadata_packer_write_f32(df_metadata_packer* self, uint16_t id, float v);
dd_status df_metadata_packer_write_f64(df_metadata_packer* self, uint16_t id, double v);
dd_status df_metadata_packer_write_xy16(df_metadata_packer* self, uint16_t id, df_xy16 v);
dd_status df_metadata_packer_write_xy32(df_metadata_packer* self, uint16_t id, df_xy32 v);
dd_status df_metadata_packer_write_str(df_metadata_packer* self, uint16_t id, dd_string v);
dd_status df_metadata_packer_write_date_pack(df_metadata_packer* self, uint16_t id, const df_date_pack* dates);

/* Resets self to header and packs all stored fields of md. Reads md, writes self. */
dd_status df_metadata_packer_pack(df_metadata_packer* self, const df_item_metadata* md);

/* Bounded reader over a packed metadata blob. Borrows data; does not allocate. */
typedef struct df_metadata_unpacker
{
	dd_reader reader;
	uint32_t version;
} df_metadata_unpacker;

typedef struct df_property_record
{
	uint16_t id;
	dd_view_u8 value;
	dd_view_u8 encoded;
} df_property_record;

/* Initializes self to read data (borrowed for the lifetime of self). Writes self. */
void df_metadata_unpacker_init(df_metadata_unpacker* self, dd_view_u8 data);

static inline size_t df_metadata_unpacker_remaining(const df_metadata_unpacker* self)
{
	return dd_reader_left(&self->reader);
}

/* True once no further (id, length, value) record can be read. Reads self. */
static inline bool df_metadata_unpacker_at_end(const df_metadata_unpacker* self)
{
	return (self->version == 0 || self->version > DF_METADATA_PACKER_VERSION) ||
	       df_metadata_unpacker_remaining(self) < 2;
}

uint16_t df_metadata_unpacker_read_id(df_metadata_unpacker* self);
df_prop_id df_metadata_unpacker_read_type(df_metadata_unpacker* self);
size_t df_metadata_unpacker_read_len(df_metadata_unpacker* self);

/* Reads the next complete record as borrowed views. Sets *has_record to false at end of stream.
   Returns DD_MALFORMED on an unsupported header or truncated record. */
dd_status df_metadata_unpacker_read_record(df_metadata_unpacker* self, df_property_record* out, bool* has_record);

void df_metadata_unpacker_read_u8(df_metadata_unpacker* self, uint8_t* v);
void df_metadata_unpacker_read_u16(df_metadata_unpacker* self, uint16_t* v);
void df_metadata_unpacker_read_i16(df_metadata_unpacker* self, int16_t* v);
void df_metadata_unpacker_read_u32(df_metadata_unpacker* self, uint32_t* v);
void df_metadata_unpacker_read_i64(df_metadata_unpacker* self, int64_t* v);
void df_metadata_unpacker_read_f32(df_metadata_unpacker* self, float* v);
void df_metadata_unpacker_read_f64(df_metadata_unpacker* self, double* v);
void df_metadata_unpacker_read_xy16(df_metadata_unpacker* self, df_xy16* v);
void df_metadata_unpacker_read_xy32(df_metadata_unpacker* self, df_xy32* v);
void df_metadata_unpacker_read_u32_compatible(df_metadata_unpacker* self, uint32_t* v);
void df_metadata_unpacker_read_u16_widening(df_metadata_unpacker* self, uint16_t* v);
void df_metadata_unpacker_read_u64_widening(df_metadata_unpacker* self, uint64_t* v);
void df_metadata_unpacker_skip_val(df_metadata_unpacker* self);
bool df_metadata_unpacker_read_date_pack(df_metadata_unpacker* self, df_date_pack* dates);
void df_metadata_unpacker_read_str(df_metadata_unpacker* self, df_interned* v);

/* Unpacks all recognized properties from self into md (which must be initialized). */
void df_metadata_unpacker_unpack(df_metadata_unpacker* self, df_item_metadata* md);

/* Finds the last record with id in data, returning a borrowed view in *out_value and setting *out_found.
   Returns DD_MALFORMED if data is corrupt. */
dd_status df_metadata_find_blob_property(dd_view_u8 data, uint16_t id, dd_view_u8* out_value, bool* out_found);

/* Rebuilds data in out_bytes (initialized df_array of uint8_t), replacing or removing id while keeping all other
   records byte for byte. Returns DD_MALFORMED if data is corrupt, DD_NO_MEMORY on allocation failure. */
dd_status df_metadata_replace_blob_property(dd_view_u8 data, uint16_t id, bool has_value, dd_view_u8 value,
                                            df_array* out_bytes);

/* Appends any unknown property records from previous to destination. On malformed previous data, restores
   destination to its original size and logs. */
void df_metadata_preserve_unknown_properties(df_metadata_packer* destination, dd_view_u8 previous);

#ifdef __cplusplus
}
#endif

#endif
