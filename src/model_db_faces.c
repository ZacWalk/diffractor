// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The face database's SQLite file: its tables, read whole into the face book at start and written one change
// at a time, each in a transaction. Owned by docs/faces.md#64-the-face-database.

#include "model_db_faces.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/strings.h"
#include "model_items.h"

#include <sqlite3.h>
#include <stdio.h>

enum
{
	DF_FACE_DB_SCHEMA_VERSION = 5,
	DF_SIGNATURE_BLOB_SIZE = 8 + DF_FACES_VECTOR_SIZE
};

static const dd_string DF_VISIBILITY_CHECK = DD_STR("CHECK(hidden IN (0,1,2))");
static const dd_string DF_TWO_STATE_CHECK = DD_STR("CHECK(hidden IN (0,1))");

static const dd_string DF_FACE_TABLES[3] =
	{DD_STR("CREATE TABLE face_people (id INTEGER PRIMARY KEY CHECK(id BETWEEN 1 AND 4294967295), "
            "name TEXT NOT NULL CHECK(length(name) > 0))"),
     DD_STR("CREATE TABLE face_marks (id INTEGER PRIMARY KEY, folder TEXT NOT NULL, name TEXT NOT NULL, "
            "x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL, position INTEGER NOT NULL, "
            "person INTEGER REFERENCES face_people(id), hidden INTEGER NOT NULL CHECK(hidden IN (0,1,2)))"),
     DD_STR("CREATE TABLE face_rejections (mark INTEGER NOT NULL REFERENCES face_marks(id) ON DELETE CASCADE, "
            "person INTEGER NOT NULL REFERENCES face_people(id), PRIMARY KEY(mark,person)) WITHOUT ROWID")};

static const dd_string DF_ALIAS_TABLE = DD_STR(
	"CREATE TABLE face_aliases (name TEXT PRIMARY KEY CHECK(length(name) > 0), "
	"person INTEGER NOT NULL REFERENCES face_people(id) ON DELETE CASCADE) WITHOUT ROWID");

static const dd_string DF_SIGNATURE_TABLES[3] =
	{DD_STR("CREATE TABLE face_signatures (id INTEGER PRIMARY KEY, key BLOB NOT NULL UNIQUE, "
            "person INTEGER REFERENCES face_people(id), hidden INTEGER NOT NULL CHECK(hidden IN (0,1,2)))"),
     DD_STR(
		 "CREATE TABLE face_signature_rejections (signature INTEGER NOT NULL REFERENCES face_signatures(id) ON DELETE "
		 "CASCADE, person INTEGER NOT NULL REFERENCES face_people(id), PRIMARY KEY(signature,person)) WITHOUT ROWID"),
     DD_STR("CREATE TABLE face_mark_signatures (mark INTEGER PRIMARY KEY REFERENCES face_marks(id) ON DELETE CASCADE, "
            "signature INTEGER NOT NULL REFERENCES face_signatures(id) DEFERRABLE INITIALLY DEFERRED)")};

static dd_string as_declared(dd_string sql, int32_t stored, dd_slice_u8 out)
{
	if (stored >= DF_FACE_DB_SCHEMA_VERSION)
	{
		return df_text_copy(out, sql);
	}
	size_t len = 0;
	if (txt_str_replace(sql, DF_VISIBILITY_CHECK, DF_TWO_STATE_CHECK, out, &len) == DD_OK && len < out.len)
	{
		out.p[len] = 0;
		return (dd_string){out.p, len};
	}
	return df_text_copy(out, sql);
}

static df_face_visibility visibility_of(int64_t stored)
{
	if (stored == 2)
	{
		return DF_FACE_VISIBILITY_NOT_A_FACE;
	}
	return stored != 0 ? DF_FACE_VISIBILITY_HIDDEN : DF_FACE_VISIBILITY_VISIBLE;
}

static void pack_key(const df_face_signature* key, uint8_t bytes[DF_SIGNATURE_BLOB_SIZE])
{
	uint32_t scale = 0;
	memcpy(&scale, &key->hash.scale, sizeof scale);
	for (size_t i = 0; i < 4u; i++)
	{
		bytes[i] = (uint8_t)(key->model >> (8u * i));
		bytes[4u + i] = (uint8_t)(scale >> (8u * i));
	}
	memcpy(bytes + 8u, key->hash.values, DF_FACES_VECTOR_SIZE);
}

static bool unpack_key(dd_view_u8 bytes, df_face_signature* out)
{
	if (bytes.len != DF_SIGNATURE_BLOB_SIZE)
	{
		return false;
	}
	df_face_signature key;
	memset(&key, 0, sizeof key);
	uint32_t scale = 0;
	for (size_t i = 0; i < 4u; i++)
	{
		key.model |= ((uint32_t)bytes.p[i]) << (8u * i);
		scale |= ((uint32_t)bytes.p[4u + i]) << (8u * i);
	}
	memcpy(&key.hash.scale, &scale, sizeof scale);
	memcpy(key.hash.values, bytes.p + 8u, DF_FACES_VECTOR_SIZE);
	if (!df_face_signature_valid(&key))
	{
		return false;
	}
	*out = key;
	return true;
}

static const char* path_collation(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_LINUX ? "BINARY" : "NOCASE";
}

static void log_db_error(sqlite3* db, dd_string what)
{
	char msg[DF_MESSAGE_CAP];
	const char* err = db != NULL ? sqlite3_errmsg(db) : "no database";
	snprintf(msg, sizeof msg, "Face database: %s [%.*s]", err != NULL ? err : "", (int)what.len,
	         what.p != NULL ? (const char*)what.p : "");
	df_log(df_cs("face_database"), df_text_of(dd_view_u8_make((const uint8_t*)msg, sizeof msg)));
}

static bool db_exec(sqlite3* db, dd_string sql)
{
	char buf[DF_MESSAGE_CAP];
	const dd_string z = df_text_copy(dd_slice_u8_make((uint8_t*)buf, sizeof buf), sql);
	if (z.len != sql.len)
	{
		return false;
	}
	const int rc = sqlite3_exec(db, buf, NULL, NULL, NULL);
	if (rc != SQLITE_OK)
	{
		log_db_error(db, sql);
	}
	return rc == SQLITE_OK;
}

static sqlite3_stmt* db_prepare(sqlite3* db, dd_string sql)
{
	sqlite3_stmt* handle = NULL;
	if (sqlite3_prepare_v2(db, (const char*)sql.p, (int)sql.len, &handle, NULL) != SQLITE_OK)
	{
		log_db_error(db, sql);
		return NULL;
	}
	return handle;
}

static dd_string stmt_text(sqlite3_stmt* stmt, int column)
{
	const uint8_t* val = (const uint8_t*)sqlite3_column_text(stmt, column);
	if (val == NULL)
	{
		return df_string_empty();
	}
	return (dd_string){val, (size_t)sqlite3_column_bytes(stmt, column)};
}

static dd_view_u8 stmt_blob(sqlite3_stmt* stmt, int column)
{
	const uint8_t* val = (const uint8_t*)sqlite3_column_blob(stmt, column);
	const int len = sqlite3_column_bytes(stmt, column);
	if (val == NULL || len <= 0)
	{
		return (dd_view_u8){NULL, 0};
	}
	return dd_view_u8_make(val, (size_t)len);
}

static dd_string table_sql(sqlite3* db, const char* name, dd_slice_u8 out)
{
	char sql[256];
	const int n = snprintf(sql, sizeof sql, "SELECT sql FROM sqlite_master WHERE type = 'table' AND name = '%s'", name);
	sqlite3_stmt* stmt = db_prepare(db, (dd_string){(const uint8_t*)sql, (size_t)n});
	if (stmt == NULL)
	{
		return df_string_empty();
	}
	dd_string result = df_string_empty();
	int rc = SQLITE_OK;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
	{
		result = df_text_copy(out, stmt_text(stmt, 0));
	}
	if (rc != SQLITE_DONE)
	{
		log_db_error(db, df_cs("table_sql"));
		result = df_string_empty();
	}
	sqlite3_finalize(stmt);
	return result;
}

static bool allow_not_a_face(sqlite3* db)
{
	int defensive = 0;
	sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, -1, &defensive);
	if (defensive != 0)
	{
		sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int*)NULL);
	}

	int64_t version = -1;
	sqlite3_stmt* ver_stmt = db_prepare(db, df_cs("PRAGMA schema_version"));
	bool ver_ok = (ver_stmt != NULL);
	if (ver_ok)
	{
		int rc = SQLITE_OK;
		while ((rc = sqlite3_step(ver_stmt)) == SQLITE_ROW)
		{
			version = sqlite3_column_int64(ver_stmt, 0);
		}
		if (rc != SQLITE_DONE || version < 0)
		{
			ver_ok = false;
		}
		sqlite3_finalize(ver_stmt);
	}

	bool ok = ver_ok && db_exec(db, df_cs("PRAGMA writable_schema = ON"));
	if (ok)
	{
		char update_sql[512];
		const int un = snprintf(update_sql, sizeof update_sql,
		                        "UPDATE sqlite_master SET sql = replace(sql, '%.*s', '%.*s') WHERE type = 'table' AND "
		                        "name IN ('face_marks','face_signatures')",
		                        (int)DF_TWO_STATE_CHECK.len, (const char*)DF_TWO_STATE_CHECK.p,
		                        (int)DF_VISIBILITY_CHECK.len, (const char*)DF_VISIBILITY_CHECK.p);
		ok = db_exec(db, (dd_string){(const uint8_t*)update_sql, (size_t)un});
	}
	if (ok)
	{
		char buf1[1024];
		char buf2[1024];
		const dd_string fm_sql = table_sql(db, "face_marks", dd_slice_u8_make((uint8_t*)buf1, sizeof buf1));
		const dd_string fs_sql = table_sql(db, "face_signatures", dd_slice_u8_make((uint8_t*)buf2, sizeof buf2));
		ok = dd_string_eq(fm_sql, DF_FACE_TABLES[1]) && dd_string_eq(fs_sql, DF_SIGNATURE_TABLES[0]);
	}
	if (ok)
	{
		char sv_sql[64];
		const int sn = snprintf(sv_sql, sizeof sv_sql, "PRAGMA schema_version = %" PRId64, version + 1);
		ok = db_exec(db, (dd_string){(const uint8_t*)sv_sql, (size_t)sn});
	}
	const bool off_ok = db_exec(db, df_cs("PRAGMA writable_schema = OFF"));
	if (defensive != 0)
	{
		sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, (int*)NULL);
	}
	return off_ok && ok;
}

static void ensure_folder_exists(dd_string folder)
{
	if (folder.len == 0)
	{
		return;
	}
	sys_file_info info;
	if (sys_path_info(folder, &info, NULL) == DD_OK)
	{
		return;
	}
	char buf[DF_PATH_CAP];
	const dd_string copy = df_text_copy(dd_slice_u8_make((uint8_t*)buf, sizeof buf), folder);
	for (size_t i = 0; i < copy.len; i++)
	{
		if ((copy.p[i] == '/' || copy.p[i] == '\\') && i > 0)
		{
			if (i == 2 && copy.p[1] == ':')
			{
				continue;
			}
			const dd_string sub = {copy.p, i};
			if (sys_path_info(sub, &info, NULL) != DD_OK)
			{
				(void)sys_dir_create(sub, NULL);
			}
		}
	}
	(void)sys_dir_create(copy, NULL);
}

void df_face_database_init(df_face_database* self)
{
	memset(self, 0, sizeof *self);
	self->data_version = -1;
}

bool df_face_database_open(df_face_database* self, dd_string path, df_face_db_access mode)
{
	df_face_database_close(self);
	self->path = df_intern(path);
	self->read_only = (mode == DF_FACE_DB_READ);
	sqlite3_initialize();

	if (!self->read_only)
	{
		ensure_folder_exists(sys_path_folder(path));
	}

	char path_buf[DF_PATH_CAP];
	const dd_string zpath = df_path_copy(dd_slice_u8_make((uint8_t*)path_buf, sizeof path_buf), path);
	if (zpath.len != path.len)
	{
		return false;
	}

	const int flags = self->read_only ? SQLITE_OPEN_READONLY : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
	sqlite3* opened = NULL;
	const int rc = sqlite3_open_v2(path_buf, &opened, flags, NULL);
	self->db = opened;
	if (rc != SQLITE_OK)
	{
		char msg[DF_MESSAGE_CAP];
		snprintf(msg, sizeof msg, "The face database could not be opened: %s", path_buf);
		df_log(df_cs("face_database_open"), df_text_of(dd_view_u8_make((const uint8_t*)msg, sizeof msg)));
		df_face_database_close(self);
		return false;
	}

	sqlite3_busy_timeout(self->db, 1000);

	int32_t stored = 0;
	{
		sqlite3_stmt* ver = db_prepare(self->db, df_cs("PRAGMA user_version"));
		if (ver == NULL)
		{
			df_face_database_close(self);
			return false;
		}
		int vrc = SQLITE_OK;
		while ((vrc = sqlite3_step(ver)) == SQLITE_ROW)
		{
			stored = (int32_t)sqlite3_column_int64(ver, 0);
		}
		sqlite3_finalize(ver);
		if (vrc != SQLITE_DONE)
		{
			df_face_database_close(self);
			return false;
		}
	}

	bool supported = (stored == 0 || (stored >= 2 && stored <= DF_FACE_DB_SCHEMA_VERSION));
	if (self->read_only)
	{
		supported = (stored == DF_FACE_DB_SCHEMA_VERSION);
	}
	size_t count = 0;
	if (supported)
	{
		sqlite3_stmt* existing = db_prepare(
			self->db, df_cs("SELECT sql FROM sqlite_master WHERE name NOT GLOB 'sqlite_*' AND type != 'index'"));
		if (existing == NULL)
		{
			supported = false;
		}
		else
		{
			int erc = SQLITE_OK;
			char decl_buf[1024];
			while ((erc = sqlite3_step(existing)) == SQLITE_ROW)
			{
				count++;
				const dd_string sql = stmt_text(existing, 0);
				bool matched = false;
				for (size_t i = 0; i < 3u; i++)
				{
					const dd_string d = as_declared(DF_FACE_TABLES[i], stored,
					                                dd_slice_u8_make((uint8_t*)decl_buf, sizeof decl_buf));
					if (dd_string_eq(sql, d))
					{
						matched = true;
						break;
					}
				}
				if (!matched && stored >= 3 && dd_string_eq(sql, DF_ALIAS_TABLE))
				{
					matched = true;
				}
				if (!matched && stored >= 4)
				{
					for (size_t i = 0; i < 3u; i++)
					{
						const dd_string d = as_declared(DF_SIGNATURE_TABLES[i], stored,
						                                dd_slice_u8_make((uint8_t*)decl_buf, sizeof decl_buf));
						if (dd_string_eq(sql, d))
						{
							matched = true;
							break;
						}
					}
				}
				if (!matched)
				{
					supported = false;
				}
			}
			sqlite3_finalize(existing);
			if (erc != SQLITE_DONE)
			{
				supported = false;
			}
			const size_t expected = stored == 0 ? 0u : (3u + (stored >= 3 ? 1u : 0u) + (stored >= 4 ? 3u : 0u));
			supported = supported && (count == expected);
		}
	}

	if (!supported)
	{
		char msg[256];
		snprintf(msg, sizeof msg, "Incompatible face database schema (version %" PRId32 "); file left unchanged",
		         stored);
		df_log(df_cs("face_database_open"), df_text_of(dd_view_u8_make((const uint8_t*)msg, sizeof msg)));
		df_face_database_close(self);
		return false;
	}

	if (!db_exec(self->db, df_cs("PRAGMA foreign_keys = ON")))
	{
		df_face_database_close(self);
		return false;
	}
	if (!self->read_only && !db_exec(self->db, df_cs("PRAGMA secure_delete = ON")))
	{
		df_face_database_close(self);
		return false;
	}

	if (stored != DF_FACE_DB_SCHEMA_VERSION)
	{
		bool ok = db_exec(self->db, df_cs("BEGIN IMMEDIATE"));
		if (stored == 0)
		{
			for (size_t i = 0; i < 3u; i++)
			{
				ok = ok && db_exec(self->db, DF_FACE_TABLES[i]);
			}
			ok = ok && db_exec(self->db, df_cs("CREATE INDEX face_marks_exact ON face_marks(folder,name); "
			                                   "CREATE INDEX face_marks_place ON face_marks(folder COLLATE NOCASE,name "
			                                   "COLLATE NOCASE)"));
		}
		if (stored < 3)
		{
			ok = ok && db_exec(self->db, DF_ALIAS_TABLE);
		}
		if (stored < 4)
		{
			for (size_t i = 0; i < 3u; i++)
			{
				ok = ok && db_exec(self->db, DF_SIGNATURE_TABLES[i]);
			}
		}
		if (stored != 0)
		{
			ok = ok && allow_not_a_face(self->db);
		}
		char uv_sql[64];
		const int uvn = snprintf(uv_sql, sizeof uv_sql, "PRAGMA user_version = %d", (int)DF_FACE_DB_SCHEMA_VERSION);
		if (!ok || !db_exec(self->db, (dd_string){(const uint8_t*)uv_sql, (size_t)uvn}) ||
		    !db_exec(self->db, df_cs("COMMIT")))
		{
			df_face_database_close(self);
			return false;
		}
	}
	return true;
}

void df_face_database_close(df_face_database* self)
{
	if (self->db != NULL)
	{
		sqlite3_close_v2(self->db);
		self->db = NULL;
	}
	self->data_version = -1;
}

static int64_t read_data_version(sqlite3* db)
{
	int64_t version = -1;
	if (db != NULL)
	{
		sqlite3_stmt* stmt = db_prepare(db, df_cs("PRAGMA data_version"));
		if (stmt != NULL)
		{
			int rc = SQLITE_OK;
			while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
			{
				version = sqlite3_column_int64(stmt, 0);
			}
			if (rc != SQLITE_DONE)
			{
				log_db_error(db, df_cs("PRAGMA data_version"));
				version = -1;
			}
			sqlite3_finalize(stmt);
		}
	}
	return version;
}

bool df_face_database_changed_elsewhere(const df_face_database* self)
{
	const int64_t now = read_data_version(self->db);
	return now < 0 || now != self->data_version;
}

static size_t find_sig_entry(const df_array* sigs, const df_face_signature* key, bool* found)
{
	const df_signature_mark_entry* p = (const df_signature_mark_entry*)sigs->p;
	size_t lo = 0;
	size_t hi = sigs->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = df_face_signature_cmp(&p[mid].key, key);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	if (found != NULL)
	{
		*found = (lo < sigs->count && df_face_signature_eq(&p[lo].key, key));
	}
	return lo;
}

bool df_face_database_load(df_face_database* self, df_face_book* book)
{
	if (self->db == NULL)
	{
		return false;
	}
	self->data_version = read_data_version(self->db);

	df_array people;
	df_array_init(&people, sizeof(df_kept_person));
	df_array aliases;
	df_array_init(&aliases, sizeof(df_face_alias));
	df_array marks;
	df_array_init(&marks, sizeof(df_picture_marks));
	df_hash marks_by_path;
	df_hash_init(&marks_by_path);
	df_array signatures;
	df_array_init(&signatures, sizeof(df_signature_mark_entry));

	bool ok = true;

	{
		sqlite3_stmt* stmt = db_prepare(self->db, df_cs("SELECT id, name FROM face_people ORDER BY id"));
		if (stmt == NULL)
		{
			ok = false;
		}
		else
		{
			int rc = SQLITE_OK;
			while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
			{
				df_kept_person* p = (df_kept_person*)df_array_push(&people);
				if (p == NULL)
				{
					ok = false;
					break;
				}
				p->id = (uint32_t)sqlite3_column_int64(stmt, 0);
				p->name = df_intern(stmt_text(stmt, 1));
			}
			if (rc != SQLITE_DONE)
			{
				log_db_error(self->db, df_cs("face_people"));
				ok = false;
			}
			sqlite3_finalize(stmt);
		}
	}

	if (ok)
	{
		sqlite3_stmt* stmt = db_prepare(self->db, df_cs("SELECT name, person FROM face_aliases"));
		if (stmt == NULL)
		{
			ok = false;
		}
		else
		{
			int rc = SQLITE_OK;
			while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
			{
				df_face_alias* a = (df_face_alias*)df_array_push(&aliases);
				if (a == NULL)
				{
					ok = false;
					break;
				}
				a->name = df_intern(stmt_text(stmt, 0));
				a->person = (uint32_t)sqlite3_column_int64(stmt, 1);
			}
			if (rc != SQLITE_DONE)
			{
				log_db_error(self->db, df_cs("face_aliases"));
				ok = false;
			}
			sqlite3_finalize(stmt);
		}
	}

	if (ok)
	{
		sqlite3_stmt* stmt = db_prepare(
			self->db, df_cs("SELECT s.key, s.person, s.hidden, r.person FROM face_signatures s "
		                    "LEFT JOIN face_signature_rejections r ON r.signature = s.id ORDER BY s.id, r.person"));
		if (stmt == NULL)
		{
			ok = false;
		}
		else
		{
			int rc = SQLITE_OK;
			while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
			{
				df_face_signature key;
				if (!unpack_key(stmt_blob(stmt, 0), &key))
				{
					ok = false;
					break;
				}
				bool found = false;
				const size_t idx = find_sig_entry(&signatures, &key, &found);
				df_signature_mark_entry* se = NULL;
				if (found)
				{
					se = (df_signature_mark_entry*)df_array_at(&signatures, idx);
				}
				else
				{
					se = (df_signature_mark_entry*)df_array_insert(&signatures, idx);
					if (se == NULL)
					{
						ok = false;
						break;
					}
					se->key = key;
					se->has_mark = true;
					df_face_mark_init(&se->mark);
				}
				se->mark.person = (uint32_t)sqlite3_column_int64(stmt, 1);
				se->mark.visibility = visibility_of(sqlite3_column_int64(stmt, 2));
				const int64_t rej = sqlite3_column_int64(stmt, 3);
				if (rej != 0)
				{
					uint32_t* rp = (uint32_t*)df_array_push(&se->mark.rejected);
					if (rp == NULL)
					{
						ok = false;
						break;
					}
					*rp = (uint32_t)rej;
				}
			}
			if (rc != SQLITE_DONE)
			{
				log_db_error(self->db, df_cs("face_signatures"));
				ok = false;
			}
			sqlite3_finalize(stmt);
		}
	}

	if (ok)
	{
		sqlite3_stmt* stmt = db_prepare(self->db,
		                                df_cs(
											"SELECT m.id, m.folder, m.name, m.x, m.y, m.w, m.h, m.position, m.person, "
											"m.hidden, r.person, b.signature, s.key FROM face_marks m "
											"LEFT JOIN face_rejections r ON r.mark = m.id "
											"LEFT JOIN face_mark_signatures b ON b.mark = m.id "
											"LEFT JOIN face_signatures s ON s.id = b.signature "
											"ORDER BY m.id, r.person"));
		if (stmt == NULL)
		{
			ok = false;
		}
		else
		{
			const dd_string sep = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS ? df_cs("\\") : df_cs("/");
			int64_t last = 0;
			df_face_mark* mark = NULL;
			int rc = SQLITE_OK;
			while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
			{
				const int64_t id = sqlite3_column_int64(stmt, 0);
				if (mark == NULL || last != id)
				{
					char path_buf[DF_PATH_CAP];
					size_t path_len = 0;
					(void)txt_str_combine2(stmt_text(stmt, 1), stmt_text(stmt, 2), sep,
					                       dd_slice_u8_make((uint8_t*)path_buf, sizeof path_buf), &path_len);
					const dd_string path = df_intern((
						dd_string){(const uint8_t*)path_buf, path_len <= sizeof path_buf ? path_len : sizeof path_buf});
					const uint64_t pk = df_item_key(path);
					uint64_t pidx64 = 0;
					df_picture_marks* pm = NULL;
					if (df_hash_get(&marks_by_path, pk, &pidx64))
					{
						pm = (df_picture_marks*)df_array_at(&marks, (size_t)pidx64);
					}
					else
					{
						const size_t pidx = marks.count;
						pm = (df_picture_marks*)df_array_push(&marks);
						if (pm == NULL || df_hash_put(&marks_by_path, pk, (uint64_t)pidx) != DD_OK)
						{
							ok = false;
							break;
						}
						pm->path = path;
						df_array_init(&pm->marks, sizeof(df_face_mark));
					}
					mark = (df_face_mark*)df_array_push(&pm->marks);
					if (mark == NULL)
					{
						ok = false;
						break;
					}
					df_face_mark_init(mark);
					mark->box = (df_rectd){sqlite3_column_double(stmt, 3), sqlite3_column_double(stmt, 4),
					                       sqlite3_column_double(stmt, 5), sqlite3_column_double(stmt, 6)};
					mark->position = (int32_t)sqlite3_column_int64(stmt, 7);
					mark->person = (uint32_t)sqlite3_column_int64(stmt, 8);
					mark->visibility = visibility_of(sqlite3_column_int64(stmt, 9));
					if (sqlite3_column_int64(stmt, 11) != 0)
					{
						if (!unpack_key(stmt_blob(stmt, 12), &mark->signature))
						{
							ok = false;
							break;
						}
						mark->has_signature = true;
					}
					last = id;
				}
				const int64_t rej = sqlite3_column_int64(stmt, 10);
				if (rej != 0)
				{
					uint32_t* rp = (uint32_t*)df_array_push(&mark->rejected);
					if (rp == NULL)
					{
						ok = false;
						break;
					}
					*rp = (uint32_t)rej;
				}
			}
			if (rc != SQLITE_DONE)
			{
				log_db_error(self->db, df_cs("face_marks"));
				ok = false;
			}
			sqlite3_finalize(stmt);
		}
	}

	df_hash_free(&marks_by_path);
	if (ok)
	{
		ok = (df_face_book_load(book, &people, &aliases, &marks, &signatures) == DD_OK);
	}
	if (!ok)
	{
		df_array_free(&people);
		df_array_free(&aliases);
		for (size_t i = 0; i < marks.count; i++)
		{
			df_picture_marks* pm = (df_picture_marks*)df_array_at(&marks, i);
			for (size_t j = 0; j < pm->marks.count; j++)
			{
				df_face_mark_free((df_face_mark*)df_array_at(&pm->marks, j));
			}
			df_array_free(&pm->marks);
		}
		df_array_free(&marks);
		for (size_t i = 0; i < signatures.count; i++)
		{
			df_signature_mark_entry* se = (df_signature_mark_entry*)df_array_at(&signatures, i);
			df_face_mark_free(&se->mark);
		}
		df_array_free(&signatures);
	}
	return ok;
}

static bool step_done(sqlite3* db, sqlite3_stmt* stmt)
{
	const int rc = sqlite3_step(stmt);
	if (rc != SQLITE_DONE)
	{
		log_db_error(db, df_cs("step"));
	}
	sqlite3_reset(stmt);
	return rc == SQLITE_DONE;
}

static bool bind_text(sqlite3_stmt* stmt, int idx, dd_string s)
{
	return sqlite3_bind_text(stmt, idx, s.p != NULL ? (const char*)s.p : "", (int)s.len, SQLITE_TRANSIENT) == SQLITE_OK;
}

static bool bind_blob(sqlite3_stmt* stmt, int idx, const uint8_t* p, size_t len)
{
	return sqlite3_bind_blob(stmt, idx, p, (int)len, SQLITE_TRANSIENT) == SQLITE_OK;
}

static bool write_tx_body(sqlite3* db, const df_book_write* write)
{
	if (write->clear &&
	    !db_exec(db, df_cs("DELETE FROM face_marks; DELETE FROM face_signatures; DELETE FROM face_people;")))
	{
		return false;
	}

	if (write->people.count > 0)
	{
		sqlite3_stmt* put = db_prepare(db, df_cs("INSERT INTO face_people (id, name) VALUES (?, ?) "
		                                         "ON CONFLICT (id) DO UPDATE SET name = excluded.name"));
		if (put == NULL)
		{
			return false;
		}
		bool ok = true;
		for (size_t i = 0; i < write->people.count; i++)
		{
			const df_kept_person* p = (const df_kept_person*)df_array_at(&write->people, i);
			if (sqlite3_bind_int64(put, 1, (int64_t)p->id) != SQLITE_OK || !bind_text(put, 2, p->name) ||
			    !step_done(db, put))
			{
				ok = false;
				break;
			}
		}
		sqlite3_finalize(put);
		if (!ok)
		{
			return false;
		}
	}

	if (write->signatures.count > 0)
	{
		sqlite3_stmt* put =
			db_prepare(db, df_cs("INSERT INTO face_signatures (key, person, hidden) VALUES (?, NULLIF(?, 0), ?) "
		                         "ON CONFLICT (key) DO UPDATE SET person = excluded.person, hidden = excluded.hidden"));
		sqlite3_stmt* remove = db_prepare(db, df_cs("DELETE FROM face_signatures WHERE key = ?"));
		sqlite3_stmt* reset = db_prepare(db, df_cs("DELETE FROM face_signature_rejections WHERE signature = "
		                                           "(SELECT id FROM face_signatures WHERE key = ?)"));
		sqlite3_stmt* reject = db_prepare(db, df_cs("INSERT INTO face_signature_rejections (signature, person) "
		                                            "VALUES ((SELECT id FROM face_signatures WHERE key = ?), ?)"));
		bool ok = (put != NULL && remove != NULL && reset != NULL && reject != NULL);
		for (size_t i = 0; ok && i < write->signatures.count; i++)
		{
			const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&write->signatures, i);
			if (!df_face_signature_valid(&se->key))
			{
				ok = false;
				break;
			}
			uint8_t bytes[DF_SIGNATURE_BLOB_SIZE];
			pack_key(&se->key, bytes);
			if (!se->has_mark)
			{
				if (!bind_blob(remove, 1, bytes, sizeof bytes) || !step_done(db, remove))
				{
					ok = false;
				}
				continue;
			}
			if (!bind_blob(put, 1, bytes, sizeof bytes) ||
			    sqlite3_bind_int64(put, 2, (int64_t)se->mark.person) != SQLITE_OK ||
			    sqlite3_bind_int64(put, 3, (int64_t)se->mark.visibility) != SQLITE_OK || !step_done(db, put) ||
			    !bind_blob(reset, 1, bytes, sizeof bytes) || !step_done(db, reset))
			{
				ok = false;
				break;
			}
			for (size_t ri = 0; ri < se->mark.rejected.count; ri++)
			{
				const uint32_t person = *(const uint32_t*)df_array_at(&se->mark.rejected, ri);
				if (!bind_blob(reject, 1, bytes, sizeof bytes) ||
				    sqlite3_bind_int64(reject, 2, (int64_t)person) != SQLITE_OK || !step_done(db, reject))
				{
					ok = false;
					break;
				}
			}
		}
		if (put != NULL)
		{
			sqlite3_finalize(put);
		}
		if (remove != NULL)
		{
			sqlite3_finalize(remove);
		}
		if (reset != NULL)
		{
			sqlite3_finalize(reset);
		}
		if (reject != NULL)
		{
			sqlite3_finalize(reject);
		}
		if (!ok)
		{
			return false;
		}
	}

	if (write->pictures.count > 0)
	{
		char remove_sql[128];
		const char* coll = path_collation();
		const int rn = snprintf(remove_sql, sizeof remove_sql,
		                        "DELETE FROM face_marks WHERE folder = ? COLLATE %s AND name = ? COLLATE %s", coll,
		                        coll);
		sqlite3_stmt* remove = db_prepare(db, (dd_string){(const uint8_t*)remove_sql, (size_t)rn});
		sqlite3_stmt* put =
			db_prepare(db, df_cs("INSERT INTO face_marks (folder, name, x, y, w, h, position, person, hidden) "
		                         "VALUES (?, ?, ?, ?, ?, ?, ?, NULLIF(?, 0), ?)"));
		sqlite3_stmt* reject = db_prepare(db, df_cs("INSERT INTO face_rejections (mark, person) VALUES (?, ?)"));
		sqlite3_stmt* link = db_prepare(db, df_cs("INSERT INTO face_mark_signatures (mark, signature) "
		                                          "VALUES (?, (SELECT id FROM face_signatures WHERE key = ?))"));
		bool ok = (remove != NULL && put != NULL && reject != NULL && link != NULL);
		for (size_t i = 0; ok && i < write->pictures.count; i++)
		{
			const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&write->pictures, i);
			const dd_string folder = sys_path_folder(pm->path);
			const dd_string name = sys_path_file_name(pm->path);
			if (!bind_text(remove, 1, folder) || !bind_text(remove, 2, name) || !step_done(db, remove))
			{
				ok = false;
				break;
			}
			for (size_t mi = 0; mi < pm->marks.count; mi++)
			{
				const df_face_mark* m = (const df_face_mark*)df_array_at(&pm->marks, mi);
				if (!bind_text(put, 1, folder) || !bind_text(put, 2, name) ||
				    sqlite3_bind_double(put, 3, m->box.x) != SQLITE_OK ||
				    sqlite3_bind_double(put, 4, m->box.y) != SQLITE_OK ||
				    sqlite3_bind_double(put, 5, m->box.width) != SQLITE_OK ||
				    sqlite3_bind_double(put, 6, m->box.height) != SQLITE_OK ||
				    sqlite3_bind_int64(put, 7, (int64_t)m->position) != SQLITE_OK ||
				    sqlite3_bind_int64(put, 8, (int64_t)m->person) != SQLITE_OK ||
				    sqlite3_bind_int64(put, 9, (int64_t)m->visibility) != SQLITE_OK || !step_done(db, put))
				{
					ok = false;
					break;
				}
				const int64_t id = (int64_t)sqlite3_last_insert_rowid(db);
				if (m->has_signature)
				{
					uint8_t bytes[DF_SIGNATURE_BLOB_SIZE];
					pack_key(&m->signature, bytes);
					if (sqlite3_bind_int64(link, 1, id) != SQLITE_OK || !bind_blob(link, 2, bytes, sizeof bytes) ||
					    !step_done(db, link))
					{
						ok = false;
						break;
					}
				}
				for (size_t ri = 0; ri < m->rejected.count; ri++)
				{
					const uint32_t person = *(const uint32_t*)df_array_at(&m->rejected, ri);
					if (sqlite3_bind_int64(reject, 1, id) != SQLITE_OK ||
					    sqlite3_bind_int64(reject, 2, (int64_t)person) != SQLITE_OK || !step_done(db, reject))
					{
						ok = false;
						break;
					}
				}
			}
		}
		if (remove != NULL)
		{
			sqlite3_finalize(remove);
		}
		if (put != NULL)
		{
			sqlite3_finalize(put);
		}
		if (reject != NULL)
		{
			sqlite3_finalize(reject);
		}
		if (link != NULL)
		{
			sqlite3_finalize(link);
		}
		if (!ok)
		{
			return false;
		}
	}

	if (write->aliases.count > 0)
	{
		sqlite3_stmt* put = db_prepare(db, df_cs("INSERT INTO face_aliases (name, person) VALUES (?, ?) "
		                                         "ON CONFLICT (name) DO UPDATE SET person = excluded.person"));
		sqlite3_stmt* remove = db_prepare(db, df_cs("DELETE FROM face_aliases WHERE name = ?"));
		bool ok = (put != NULL && remove != NULL);
		for (size_t i = 0; ok && i < write->aliases.count; i++)
		{
			const df_face_alias* al = (const df_face_alias*)df_array_at(&write->aliases, i);
			if (al->person != 0)
			{
				if (!bind_text(put, 1, al->name) || sqlite3_bind_int64(put, 2, (int64_t)al->person) != SQLITE_OK ||
				    !step_done(db, put))
				{
					ok = false;
				}
			}
			else
			{
				if (!bind_text(remove, 1, al->name) || !step_done(db, remove))
				{
					ok = false;
				}
			}
		}
		if (put != NULL)
		{
			sqlite3_finalize(put);
		}
		if (remove != NULL)
		{
			sqlite3_finalize(remove);
		}
		if (!ok)
		{
			return false;
		}
	}

	if (write->people_removed.count > 0)
	{
		sqlite3_stmt* remove = db_prepare(db, df_cs("DELETE FROM face_people WHERE id = ?"));
		if (remove == NULL)
		{
			return false;
		}
		bool ok = true;
		for (size_t i = 0; i < write->people_removed.count; i++)
		{
			const uint32_t id = *(const uint32_t*)df_array_at(&write->people_removed, i);
			if (sqlite3_bind_int64(remove, 1, (int64_t)id) != SQLITE_OK || !step_done(db, remove))
			{
				ok = false;
				break;
			}
		}
		sqlite3_finalize(remove);
		if (!ok)
		{
			return false;
		}
	}

	return db_exec(db, df_cs("COMMIT;"));
}

bool df_face_database_write(const df_face_database* self, const df_book_write* write)
{
	if (self->db == NULL || self->read_only || df_book_write_empty(write))
	{
		return false;
	}
	if (!db_exec(self->db, df_cs("BEGIN IMMEDIATE;")))
	{
		return false;
	}
	if (!write_tx_body(self->db, write))
	{
		if (sqlite3_get_autocommit(self->db) == 0)
		{
			sqlite3_exec(self->db, "ROLLBACK;", NULL, NULL, NULL);
		}
		return false;
	}
	if (write->clear && write->people.count == 0 && write->pictures.count == 0 && write->signatures.count == 0)
	{
		(void)db_exec(self->db, df_cs("VACUUM;"));
	}
	return true;
}
