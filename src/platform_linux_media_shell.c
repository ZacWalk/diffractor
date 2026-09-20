// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux stand-ins for Diffractor's Windows-only media-shell integrations (scanner, burner, wallpaper,
// shell property store). Portable devices (MTP) live in platform_linux_mtp.c.

#include "platform_media_shell.h"
#include "model_items.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void df_portable_copy_result_init(df_portable_copy_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->copied, sizeof(dd_string));
	df_array_init(&r->unreadable, sizeof(df_portable_unreadable));
	r->stopped.code = DF_FILE_OP_OK;
}

void df_portable_copy_result_free(df_portable_copy_result* r)
{
	df_array_free(&r->copied);
	df_array_free(&r->unreadable);
}

void df_shell_metadata_result_init(df_shell_metadata_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->authors, sizeof(dd_string));
	df_array_init(&r->tags, sizeof(dd_string));
}

void df_shell_metadata_result_free(df_shell_metadata_result* r)
{
	df_array_free(&r->authors);
	df_array_free(&r->tags);
}

void df_shell_properties_init(df_shell_properties* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->keywords, sizeof(dd_string));
	df_array_init(&p->thumbnail, sizeof(uint8_t));
}

void df_shell_properties_free(df_shell_properties* p)
{
	df_array_free(&p->keywords);
	df_array_free(&p->thumbnail);
}

void df_bgra_pixels_init(df_bgra_pixels* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->pixels, sizeof(uint8_t));
}

void df_bgra_pixels_free(df_bgra_pixels* p)
{
	df_array_free(&p->pixels);
}

bool df_can_set_desktop_wallpaper(void)
{
	return false;
}

void df_set_desktop_wallpaper(dd_string path)
{
	(void)path;
}

bool df_has_burner(void)
{
	return false;
}

bool df_burn_to_cd(dd_view_string files, dd_view_string folders)
{
	(void)files;
	(void)folders;
	return false;
}

bool df_can_scan(void)
{
	return false;
}

df_scan_result df_scan(dd_string save_path)
{
	(void)save_path;
	df_scan_result r;
	memset(&r, 0, sizeof r);
	return r;
}

df_file_op_result df_write_shell_tags(dd_string path, dd_view_string tags)
{
	(void)path;
	(void)tags;
	df_file_op_result r;
	memset(&r, 0, sizeof r);
	r.code = DF_FILE_OP_FAILED;
	df_text_copy(dd_slice_of(r.error_message, sizeof r.error_message),
	             df_cs("shell tags are not available on this platform"));
	return r;
}

df_file_op_result df_write_shell_metadata(dd_string path, const df_shell_metadata_result* values)
{
	(void)path;
	(void)values;
	df_file_op_result r;
	memset(&r, 0, sizeof r);
	r.code = DF_FILE_OP_FAILED;
	df_text_copy(dd_slice_of(r.error_message, sizeof r.error_message),
	             df_cs("shell properties are not available on this platform"));
	return r;
}

df_shell_metadata_result df_read_shell_metadata(dd_string path)
{
	(void)path;
	df_shell_metadata_result r;
	df_shell_metadata_result_init(&r);
	return r;
}

df_cached_file_properties_response df_read_shell_properties(dd_string path, df_shell_properties* properties_out)
{
	(void)path;
	(void)properties_out;
	return DF_SHELL_PROPS_FAIL;
}

df_cached_file_properties_response df_get_shell_thumbnail(dd_string path, ld_size requested_extent, bool allow_network,
                                                          df_bgra_pixels* thumbnail_out)
{
	(void)path;
	(void)requested_extent;
	(void)allow_network;
	(void)thumbnail_out;
	return DF_SHELL_PROPS_FAIL;
}

bool df_platform_can_print(void)
{
	return false;
}

void df_platform_print(const df_item_set* items)
{
	(void)items;
}

bool df_platform_can_share_files(void)
{
	return false;
}

bool df_share_files(dd_view_string paths, dd_string title)
{
	(void)paths;
	(void)title;
	return false;
}

bool df_platform_can_send_mail(void)
{
	return false;
}

df_mail_result df_send_mail(dd_view_string paths)
{
	(void)paths;
	return DF_MAIL_FAILED;
}

bool df_platform_can_eject(void)
{
	return false;
}

bool df_platform_eject(dd_string path)
{
	(void)path;
	return false;
}

bool df_platform_can_show_file_properties(void)
{
	return false;
}

void df_show_file_properties(struct ui_window* window, dd_view_string paths)
{
	(void)window;
	(void)paths;
}

dd_status df_platform_install(dd_string installer_path, dd_string target_folder, dd_string expected_signer,
                              dd_error* error)
{
	(void)installer_path;
	(void)target_folder;
	(void)expected_signer;
	if (error != NULL)
	{
		df_text_copy(dd_slice_of((uint8_t*)error->text, sizeof error->text),
		             df_cs("installer launch is not supported on this platform"));
		error->status = DD_UNSUPPORTED;
	}
	return DD_UNSUPPORTED;
}

dd_status df_platform_copy_symlink(dd_string src, dd_string dst, bool replace_existing, dd_error* error)
{
	char src_c[DF_PATH_CAP];
	char dst_c[DF_PATH_CAP];
	char target_c[DF_PATH_CAP];
	if (src.len == 0 || src.len >= sizeof src_c || dst.len == 0 || dst.len >= sizeof dst_c)
	{
		return DD_INVALID_ARGUMENT;
	}
	memcpy(src_c, src.p, src.len);
	src_c[src.len] = '\0';
	memcpy(dst_c, dst.p, dst.len);
	dst_c[dst.len] = '\0';

	const ssize_t target_len = readlink(src_c, target_c, sizeof target_c - 1);
	if (target_len < 0)
	{
		if (error != NULL)
		{
			error->status = DD_IO;
			df_text_copy(dd_slice_of((uint8_t*)error->text, sizeof error->text), dd_string_cstr(strerror(errno)));
		}
		return DD_IO;
	}
	target_c[target_len] = '\0';

	struct stat st;
	if (lstat(dst_c, &st) == 0)
	{
		if (!replace_existing)
		{
			return DD_EXISTS;
		}
		if (unlink(dst_c) != 0)
		{
			if (error != NULL)
			{
				error->status = DD_IO;
				df_text_copy(dd_slice_of((uint8_t*)error->text, sizeof error->text), dd_string_cstr(strerror(errno)));
			}
			return DD_IO;
		}
	}

	if (symlink(target_c, dst_c) != 0)
	{
		if (error != NULL)
		{
			error->status = DD_IO;
			df_text_copy(dd_slice_of((uint8_t*)error->text, sizeof error->text), dd_string_cstr(strerror(errno)));
		}
		return DD_IO;
	}
	return DD_OK;
}

void df_platform_assoc_handlers(dd_string extension, df_array* out)
{
	(void)extension;
	(void)out;
}

bool df_platform_invoke_assoc_handler(dd_string extension, dd_string handler_name, dd_view_string paths)
{
	(void)extension;
	(void)handler_name;
	(void)paths;
	return false;
}

#if !defined(__linux__)
dd_status df_portable_devices(df_array* out)
{
	(void)out;
	return DD_OK;
}

dd_status df_portable_device_files(dd_string device_id, dd_view_string top_folders, const df_cancel* cancel,
                                   uint32_t cancel_gen, df_array* out)
{
	(void)device_id;
	(void)top_folders;
	(void)cancel;
	(void)cancel_gen;
	(void)out;
	return DD_OK;
}

dd_status df_copy_from_portable_device(dd_string device_id, df_portable_copy_view files, const df_cancel* cancel,
                                       uint32_t cancel_gen, df_portable_progress_fn progress, void* progress_ctx,
                                       df_portable_copy_result* out)
{
	(void)device_id;
	(void)files;
	(void)cancel;
	(void)cancel_gen;
	(void)progress;
	(void)progress_ctx;
	(void)out;
	return DD_OK;
}
#endif
