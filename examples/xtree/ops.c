/* xtree clone by Zac Walker. 1991 C programing assignment at QUT
 *
 * File and directory operations plus the Text/Hex file viewer for XTree.
 * Uses a single shared 4 KiB buffer (g_io_buf) for streaming copies and
 * sliding-window file viewing so memory usage stays small on an IBM 5150.
 */

#include "xtree.h"

/* ---- wildcard rename mask (e.g. "FOO.TXT" + "*.BAK" -> "FOO.BAK") ---- */

static void apply_rename_mask(const char* orig, const char* mask, char* out)
{
	char ob[9];
	char oe[4];
	char mb[9];
	char me[4];
	char rb[9];
	char re[4];
	int i;
	int dot = -1;
	int has_dot = 0;
	int b = 0;
	int e = 0;

	for (i = 0; orig[i] != 0; i = i + 1)
	{
		if (orig[i] == '.') dot = i;
	}
	for (i = 0; orig[i] != 0 && (dot < 0 || i < dot) && b < 8; i = i + 1)
	{
		ob[b] = x_upper(orig[i]);
		b = b + 1;
	}
	ob[b] = 0;
	if (dot >= 0)
	{
		for (i = dot + 1; orig[i] != 0 && e < 3; i = i + 1)
		{
			oe[e] = x_upper(orig[i]);
			e = e + 1;
		}
	}
	oe[e] = 0;

	dot = -1;
	b = 0;
	e = 0;
	for (i = 0; mask[i] != 0; i = i + 1)
	{
		if (mask[i] == '.')
		{
			dot = i;
			has_dot = 1;
		}
	}
	for (i = 0; mask[i] != 0 && (dot < 0 || i < dot) && b < 8; i = i + 1)
	{
		mb[b] = x_upper(mask[i]);
		b = b + 1;
	}
	mb[b] = 0;
	if (dot >= 0)
	{
		for (i = dot + 1; mask[i] != 0 && e < 3; i = i + 1)
		{
			me[e] = x_upper(mask[i]);
			e = e + 1;
		}
	}
	me[e] = 0;

	/* Base name */
	b = 0;
	for (i = 0; mb[i] != 0 && b < 8; i = i + 1)
	{
		if (mb[i] == '*')
		{
			int j = i;
			while (ob[j] != 0 && b < 8)
			{
				rb[b] = ob[j];
				b = b + 1;
				j = j + 1;
			}
			break;
		}
		else if (mb[i] == '?')
		{
			if (ob[i] != 0)
			{
				rb[b] = ob[i];
				b = b + 1;
			}
		}
		else
		{
			rb[b] = mb[i];
			b = b + 1;
		}
	}
	rb[b] = 0;

	/* Extension */
	e = 0;
	if (!has_dot)
	{
		re[0] = 0;
	}
	else
	{
		for (i = 0; me[i] != 0 && e < 3; i = i + 1)
		{
			if (me[i] == '*')
			{
				int j = i;
				while (oe[j] != 0 && e < 3)
				{
					re[e] = oe[j];
					e = e + 1;
					j = j + 1;
				}
				break;
			}
			else if (me[i] == '?')
			{
				if (oe[i] != 0)
				{
					re[e] = oe[i];
					e = e + 1;
				}
			}
			else
			{
				re[e] = me[i];
				e = e + 1;
			}
		}
		re[e] = 0;
	}

	x_strcpy(out, rb);
	if (re[0] != 0)
	{
		x_strcat(out, ".");
		x_strcat(out, re);
	}
}

/* ---- destination path helpers ---- */

static void normalize_dest_dir(const char* raw, char* out, int cap)
{
	int len;
	x_memset(out, 0, cap);
	if (raw[0] != 0 && raw[1] == ':')
	{
		out[0] = x_upper(raw[0]);
		out[1] = ':';
		if (raw[2] == '\\' || raw[2] == '/')
		{
			x_strncpy(out + 2, raw + 2, cap - 2);
		}
		else if (raw[2] == 0)
		{
			out[2] = '\\';
			out[3] = 0;
		}
		else
		{
			out[2] = '\\';
			x_strncpy(out + 3, raw + 2, cap - 3);
		}
	}
	else if (raw[0] == '\\' || raw[0] == '/')
	{
		out[0] = (char)('A' + g_drive);
		out[1] = ':';
		x_strncpy(out + 2, raw, cap - 2);
	}
	else
	{
		dir_full_path(cur_dir_index(), out, cap);
		if (raw[0] != 0)
		{
			len = x_strlen(out);
			if (len > 0 && out[len - 1] != '\\' && len < cap - 1)
			{
				out[len] = '\\';
				len = len + 1;
				out[len] = 0;
			}
			x_strncpy(out + len, raw, cap - len);
		}
	}
	for (len = 0; out[len] != 0; len = len + 1)
	{
		if (out[len] == '/') out[len] = '\\';
		else out[len] = x_upper(out[len]);
	}
	while (len > 3 && out[len - 1] == '\\')
	{
		out[len - 1] = 0;
		len = len - 1;
	}
}

static void ensure_dir_chain(const char* path)
{
	char tmp[MAX_PATH];
	int i;
	int len = x_strlen(path);

	x_strncpy(tmp, path, MAX_PATH);
	for (i = 3; i <= len; i = i + 1)
	{
		if (tmp[i] == '\\' || tmp[i] == 0)
		{
			char saved = tmp[i];
			tmp[i] = 0;
			dos_mkdir(tmp);
			tmp[i] = saved;
		}
	}
}

static void join_path_file(const char* dir, const char* name, char* out, int cap)
{
	int len;
	x_strncpy(out, dir, cap);
	len = x_strlen(out);
	if (len > 0 && out[len - 1] != '\\' && len < cap - 1)
	{
		out[len] = '\\';
		len = len + 1;
		out[len] = 0;
	}
	x_strncpy(out + len, name, cap - len);
}

/* ---- streaming copy of one file (returns 1=ok, 0=err, -1=cancelled) ---- */

static int copy_one_file(const char* src, const char* dst)
{
	int in_h;
	int out_h;
	unsigned short fdate = 0;
	unsigned short ftime = 0;
	unsigned char attr = ATTR_ARC;
	int got;
	int wrote;
	int ok = 1;

	if (x_stricmp(src, dst) == 0) return 0;
	dos_get_attr(src, &attr);
	in_h = dos_open(src, 0);
	if (in_h < 0) return 0;
	dos_get_ftime(in_h, &fdate, &ftime);

	out_h = dos_create(dst, 0);
	if (out_h < 0)
	{
		dos_close(in_h);
		return 0;
	}

	for (;;)
	{
		got = dos_read(in_h, g_io_buf, IO_BUFSIZE);
		if (got < 0)
		{
			ok = 0;
			break;
		}
		if (got == 0) break;
		wrote = dos_write(out_h, g_io_buf, got);
		if (wrote != got)
		{
			ok = 0;
			break;
		}
		if (kb_check_cancel())
		{
			ok = -1;
			break;
		}
	}

	if (ok == 1) dos_set_ftime(out_h, fdate, ftime);
	dos_close(out_h);
	dos_close(in_h);
	if (ok != 1)
	{
		dos_delete(dst);
		return ok;
	}
	dos_set_attr(dst, (unsigned char)((attr & 0x27) | ATTR_ARC));
	return 1;
}

/* ---- collect operation targets (single highlighted or tagged in view) ---- */

static int count_tagged_in_view(void)
{
	int count = 0;
	int i;
	for (i = 0; i < g_view_count; i = i + 1)
	{
		if ((g_files[g_view_files[i]].flags & FFLAG_TAG) != 0) count = count + 1;
	}
	return count;
}

static void refresh_current_drive(void)
{
	char cur_path[MAX_PATH];
	int saved_mode = g_mode;
	dir_full_path(cur_dir_index(), cur_path, MAX_PATH);
	scan_drive(g_drive, cur_path);
	if (saved_mode == MODE_BRANCH || saved_mode == MODE_SHOWALL || saved_mode == MODE_TAGGED ||
	    saved_mode == MODE_FILE_EXPANDED || saved_mode == MODE_FILE_NORMAL)
	{
		g_mode = saved_mode;
		rebuild_view_list();
		clamp_cursors();
	}
}

/* ---- Copy / Ctrl-Copy / Alt-Copy ---- */

void op_copy_files(int tagged, int preserve_tree)
{
	char mask[16];
	char dest_in[MAX_PATH];
	char dest_base[MAX_PATH];
	char src_path[MAX_PATH];
	char dst_dir[MAX_PATH];
	char dst_path[MAX_PATH];
	char new_name[16];
	char msg[SCR_COLS];
	int replace_all = 0;
	int copied = 0;
	int i;

	if (g_view_count <= 0) return;
	if (tagged && count_tagged_in_view() == 0)
	{
		ui_pause_error("No tagged files to copy");
		return;
	}

	if (preserve_tree)
	{
		x_strcpy(mask, "*.*");
		dest_in[0] = 0;
		if (!ui_prompt_line("ALT-COPY tagged to drive (e.g. A: or C:\\BAK):", dest_in, MAX_PATH - 1) || dest_in[0] == 0)
		{
			return;
		}
		if (dest_in[1] == 0)
		{
			dest_in[1] = ':';
			dest_in[2] = '\\';
			dest_in[3] = 0;
		}
		normalize_dest_dir(dest_in, dest_base, MAX_PATH);
	}
	else
	{
		int fi = cur_file_index();
		if (tagged) x_strcpy(mask, "*.*");
		else x_strcpy(mask, g_files[fi].name);
		if (!ui_prompt_line(tagged ? "COPY tagged files as:" : "COPY file as:", mask, 12) || mask[0] == 0) return;
		x_strupper(mask);

		dest_in[0] = 0;
		if (!ui_prompt_line("to directory:", dest_in, MAX_PATH - 1) || dest_in[0] == 0) return;
		normalize_dest_dir(dest_in, dest_base, MAX_PATH);
	}

	if (tagged)
	{
		int k = ui_prompt_key("Automatically replace existing files? (Y)es (N)o (ESC cancel)");
		if (k == 0) return;
		if (k == 'Y') replace_all = 1;
	}

	for (i = 0; i < g_view_count; i = i + 1)
	{
		int fi = g_view_files[i];
		unsigned char existing_attr;
		int rc;

		if (tagged)
		{
			if ((g_files[fi].flags & FFLAG_TAG) == 0) continue;
		}
		else if (i != g_file_cur)
		{
			continue;
		}

		file_full_path(fi, src_path, MAX_PATH);
		apply_rename_mask(g_files[fi].name, mask, new_name);
		if (preserve_tree)
		{
			char src_dir[MAX_PATH];
			dir_full_path(g_files[fi].dir, src_dir, MAX_PATH);
			x_strncpy(dst_dir, dest_base, MAX_PATH);
			if (src_dir[3] != 0)
			{
				int dl = x_strlen(dst_dir);
				if (dl > 0 && dst_dir[dl - 1] != '\\' && dl < MAX_PATH - 1)
				{
					dst_dir[dl] = '\\';
					dst_dir[dl + 1] = 0;
				}
				x_strncpy(dst_dir + x_strlen(dst_dir), src_dir + 3, MAX_PATH - x_strlen(dst_dir));
			}
			ensure_dir_chain(dst_dir);
		}
		else
		{
			x_strncpy(dst_dir, dest_base, MAX_PATH);
		}
		join_path_file(dst_dir, new_name, dst_path, MAX_PATH);

		if (x_stricmp(src_path, dst_path) == 0)
		{
			ui_pause_error("Cannot copy file onto itself");
			if (!tagged) break;
			continue;
		}

		if (dos_get_attr(dst_path, &existing_attr))
		{
			if (!replace_all)
			{
				int k;
				x_strncpy(msg, "Replace ", SCR_COLS);
				x_strncat(msg, dst_path, SCR_COLS - 25);
				x_strncat(msg, "? (Y)es (N)o (A)ll (ESC)", SCR_COLS);
				k = ui_prompt_key(msg);
				if (k == 0) break;
				if (k == 'A') replace_all = 1;
				else if (k != 'Y') continue;
			}
			if ((existing_attr & ATTR_RO) != 0) dos_set_attr(dst_path, 0);
		}

		x_strncpy(msg, "Copying ", SCR_COLS);
		x_strncat(msg, g_files[fi].name, SCR_COLS);
		x_strncat(msg, " -> ", SCR_COLS);
		x_strncat(msg, dst_path, SCR_COLS);
		draw_status_msg(msg, 0);

		rc = copy_one_file(src_path, dst_path);
		if (rc < 0) break;
		if (rc == 0)
		{
			x_strcpy(msg, "Error copying ");
			x_strcat(msg, g_files[fi].name);
			ui_pause_error(msg);
			if (!tagged) break;
		}
		else
		{
			copied = copied + 1;
		}
	}

	if (copied > 0)
	{
		if (x_upper(dest_base[0]) == (char)('A' + g_drive)) refresh_current_drive();
		else dos_disk_free(g_drive + 1, &g_disk_free);
	}
}

/* ---- Move / Ctrl-Move ---- */

void op_move_files(int tagged)
{
	char mask[16];
	char dest_in[MAX_PATH];
	char dest_base[MAX_PATH];
	char src_path[MAX_PATH];
	char dst_path[MAX_PATH];
	char new_name[16];
	char msg[SCR_COLS];
	int replace_all = 0;
	int moved = 0;
	int same_drive;
	int i;

	if (g_view_count <= 0) return;
	if (tagged && count_tagged_in_view() == 0)
	{
		ui_pause_error("No tagged files to move");
		return;
	}

	if (tagged) x_strcpy(mask, "*.*");
	else x_strcpy(mask, g_files[cur_file_index()].name);
	if (!ui_prompt_line(tagged ? "MOVE tagged files as:" : "MOVE file as:", mask, 12) || mask[0] == 0) return;
	x_strupper(mask);

	dest_in[0] = 0;
	if (!ui_prompt_line("to directory:", dest_in, MAX_PATH - 1) || dest_in[0] == 0) return;
	normalize_dest_dir(dest_in, dest_base, MAX_PATH);
	same_drive = (x_upper(dest_base[0]) == (char)('A' + g_drive));

	if (tagged)
	{
		int k = ui_prompt_key("Automatically replace existing files? (Y)es (N)o (ESC cancel)");
		if (k == 0) return;
		if (k == 'Y') replace_all = 1;
	}

	for (i = 0; i < g_view_count; i = i + 1)
	{
		int fi = g_view_files[i];
		unsigned char existing_attr;
		int ok = 0;

		if (tagged)
		{
			if ((g_files[fi].flags & FFLAG_TAG) == 0) continue;
		}
		else if (i != g_file_cur)
		{
			continue;
		}

		file_full_path(fi, src_path, MAX_PATH);
		apply_rename_mask(g_files[fi].name, mask, new_name);
		join_path_file(dest_base, new_name, dst_path, MAX_PATH);

		if (x_stricmp(src_path, dst_path) == 0) continue;

		if (dos_get_attr(dst_path, &existing_attr))
		{
			if (!replace_all)
			{
				int k;
				x_strncpy(msg, "Replace ", SCR_COLS);
				x_strncat(msg, dst_path, SCR_COLS - 25);
				x_strncat(msg, "? (Y)es (N)o (A)ll (ESC)", SCR_COLS);
				k = ui_prompt_key(msg);
				if (k == 0) break;
				if (k == 'A') replace_all = 1;
				else if (k != 'Y') continue;
			}
			if ((existing_attr & ATTR_RO) != 0) dos_set_attr(dst_path, 0);
			dos_delete(dst_path);
		}

		x_strncpy(msg, "Moving ", SCR_COLS);
		x_strncat(msg, g_files[fi].name, SCR_COLS);
		draw_status_msg(msg, 0);

		if (same_drive)
		{
			ok = dos_rename(src_path, dst_path);
		}
		else
		{
			int rc = copy_one_file(src_path, dst_path);
			if (rc < 0) break;
			if (rc == 1)
			{
				if ((g_files[fi].attr & ATTR_RO) != 0) dos_set_attr(src_path, 0);
				ok = dos_delete(src_path);
			}
		}

		if (!ok)
		{
			x_strcpy(msg, "Cannot move ");
			x_strcat(msg, g_files[fi].name);
			ui_pause_error(msg);
			if (!tagged) break;
		}
		else
		{
			moved = moved + 1;
		}
	}

	if (moved > 0) refresh_current_drive();
}

/* ---- Delete / Ctrl-Delete ---- */

void op_delete_files(int tagged)
{
	char path[MAX_PATH];
	char msg[SCR_COLS];
	int confirm_each = 1;
	int deleted = 0;
	int i;

	if (g_view_count <= 0) return;

	if (!tagged)
	{
		int fi = cur_file_index();
		x_strcpy(msg, "Delete ");
		x_strcat(msg, g_files[fi].name);
		x_strcat(msg, "? (Y/N)");
		if (!ui_prompt_yn(msg)) return;
		file_full_path(fi, path, MAX_PATH);
		if ((g_files[fi].attr & ATTR_RO) != 0)
		{
			if (!ui_prompt_yn("File is Read-Only. Delete anyway? (Y/N)")) return;
			dos_set_attr(path, 0);
		}
		if (!dos_delete(path))
		{
			ui_pause_error("Cannot delete file");
			return;
		}
		remove_file_entry(fi);
		dos_disk_free(g_drive + 1, &g_disk_free);
		recompute_stats();
		rebuild_view_list();
		clamp_cursors();
		return;
	}

	if (count_tagged_in_view() == 0)
	{
		ui_pause_error("No tagged files to delete");
		return;
	}
	{
		int k = ui_prompt_key("Delete tagged files: Confirm each? (Y)es (N)o (ESC cancel)");
		if (k == 0) return;
		confirm_each = (k != 'N');
	}

	/* Walk backwards so removing from g_files[] stays simple via refresh */
	for (i = 0; i < g_view_count; i = i + 1)
	{
		int fi = g_view_files[i];
		if ((g_files[fi].flags & FFLAG_TAG) == 0) continue;
		file_full_path(fi, path, MAX_PATH);
		if (confirm_each)
		{
			int k;
			x_strcpy(msg, "Delete ");
			x_strcat(msg, g_files[fi].name);
			x_strcat(msg, "? (Y)es (N)o (A)ll (ESC)");
			k = ui_prompt_key(msg);
			if (k == 0) break;
			if (k == 'A') confirm_each = 0;
			else if (k != 'Y') continue;
		}
		if ((g_files[fi].attr & ATTR_RO) != 0) dos_set_attr(path, 0);
		if (dos_delete(path))
		{
			g_files[fi].name[0] = 0; /* mark for compaction */
			deleted = deleted + 1;
		}
		if (kb_check_cancel()) break;
	}

	if (deleted > 0)
	{
		int dst = 0;
		for (i = 0; i < g_file_count; i = i + 1)
		{
			if (g_files[i].name[0] == 0) continue;
			if (dst != i) g_files[dst] = g_files[i];
			dst = dst + 1;
		}
		g_file_count = dst;
		dos_disk_free(g_drive + 1, &g_disk_free);
		recompute_stats();
		rebuild_view_list();
		clamp_cursors();
	}
}

/* ---- Rename / Ctrl-Rename ---- */

void op_rename_files(int tagged)
{
	char mask[16];
	char old_path[MAX_PATH];
	char dir_path[MAX_PATH];
	char new_path[MAX_PATH];
	char new_name[16];
	char msg[SCR_COLS];
	int i;

	if (g_view_count <= 0) return;
	if (tagged && count_tagged_in_view() == 0)
	{
		ui_pause_error("No tagged files to rename");
		return;
	}

	if (tagged) x_strcpy(mask, "*.*");
	else x_strcpy(mask, g_files[cur_file_index()].name);

	if (!ui_prompt_line(tagged ? "RENAME tagged files to (wildcards ok):" : "RENAME file to:", mask, 12) ||
	    mask[0] == 0)
	{
		return;
	}
	x_strupper(mask);

	for (i = 0; i < g_view_count; i = i + 1)
	{
		int fi = g_view_files[i];
		if (tagged)
		{
			if ((g_files[fi].flags & FFLAG_TAG) == 0) continue;
		}
		else if (i != g_file_cur)
		{
			continue;
		}

		apply_rename_mask(g_files[fi].name, mask, new_name);
		if (new_name[0] == 0 || x_stricmp(new_name, g_files[fi].name) == 0) continue;

		file_full_path(fi, old_path, MAX_PATH);
		dir_full_path(g_files[fi].dir, dir_path, MAX_PATH);
		join_path_file(dir_path, new_name, new_path, MAX_PATH);

		if (dos_rename(old_path, new_path))
		{
			x_strncpy(g_files[fi].name, new_name, 13);
		}
		else
		{
			x_strcpy(msg, "Cannot rename ");
			x_strcat(msg, g_files[fi].name);
			ui_pause_error(msg);
			if (!tagged) break;
		}
	}

	apply_filespec();
	recompute_stats();
	rebuild_view_list();
	clamp_cursors();
}

/* ---- Attributes / Ctrl-Attributes ---- */

static void apply_attr_expr(unsigned char* attr, const char* expr)
{
	int sign = 1;
	int i = 0;
	while (expr[i] != 0)
	{
		char c = x_upper(expr[i]);
		if (c == '+') sign = 1;
		else if (c == '-') sign = 0;
		else
		{
			unsigned char bit = 0;
			if (c == 'R') bit = ATTR_RO;
			else if (c == 'A') bit = ATTR_ARC;
			else if (c == 'H') bit = ATTR_HID;
			else if (c == 'S') bit = ATTR_SYS;
			if (bit != 0)
			{
				if (sign) *attr = (unsigned char)(*attr | bit);
				else *attr = (unsigned char)(*attr & ~bit);
			}
		}
		i = i + 1;
	}
}

void op_attr_files(int tagged)
{
	char prompt[SCR_COLS];
	char expr[16];
	char path[MAX_PATH];
	char dt[10];
	char tm[8];
	char at[6];
	int i;

	if (g_view_count <= 0) return;
	if (tagged && count_tagged_in_view() == 0)
	{
		ui_pause_error("No tagged files");
		return;
	}

	if (!tagged)
	{
		int fi = cur_file_index();
		fmt_date(g_files[fi].date, dt);
		fmt_time(g_files[fi].time, tm);
		fmt_attr(g_files[fi].attr, at);
		x_strcpy(prompt, g_files[fi].name);
		x_strcat(prompt, " ");
		x_strcat(prompt, dt);
		x_strcat(prompt, " ");
		x_strcat(prompt, tm);
		x_strcat(prompt, " [");
		x_strcat(prompt, at);
		x_strcat(prompt, "] (+/-RAHS):");
	}
	else
	{
		x_strcpy(prompt, "ATTRIBUTES for tagged files (+/- R A H S):");
	}

	expr[0] = 0;
	if (!ui_prompt_line(prompt, expr, 12) || expr[0] == 0) return;

	for (i = 0; i < g_view_count; i = i + 1)
	{
		int fi = g_view_files[i];
		unsigned char a;
		if (tagged)
		{
			if ((g_files[fi].flags & FFLAG_TAG) == 0) continue;
		}
		else if (i != g_file_cur)
		{
			continue;
		}
		a = (unsigned char)(g_files[fi].attr & 0x27);
		apply_attr_expr(&a, expr);
		file_full_path(fi, path, MAX_PATH);
		if (dos_set_attr(path, a)) g_files[fi].attr = a;
	}
}

/* ---- Directory operations ---- */

void op_makedir(void)
{
	char name[16];
	char base[MAX_PATH];
	char full[MAX_PATH];
	int parent = cur_dir_index();

	name[0] = 0;
	if (!ui_prompt_line("MAKE directory name:", name, 12) || name[0] == 0) return;
	x_strupper(name);

	dir_full_path(parent, base, MAX_PATH);
	join_path_file(base, name, full, MAX_PATH);
	if (!dos_mkdir(full))
	{
		ui_pause_error("Cannot create directory");
		return;
	}
	if (g_dir_count < MAX_DIRS && g_dirs[parent].depth < MAX_DEPTH)
	{
		struct DirEntry* d = &g_dirs[g_dir_count];
		x_strncpy(d->name, name, 13);
		d->parent = (short)parent;
		d->depth = (unsigned char)(g_dirs[parent].depth + 1);
		g_dir_count = g_dir_count + 1;
		rebuild_tree_order();
		g_dir_cur = g_dirs[g_dir_count - 1].tree_pos;
		recompute_stats();
		rebuild_view_list();
		clamp_cursors();
	}
}

void op_deletedir(void)
{
	int cur = cur_dir_index();
	char path[MAX_PATH];
	char msg[SCR_COLS];
	int i;

	if (cur == 0)
	{
		ui_pause_error("Cannot delete root directory");
		return;
	}
	if (g_dirs[cur].first_child >= 0)
	{
		ui_pause_error("Directory has subdirectories");
		return;
	}
	for (i = 0; i < g_file_count; i = i + 1)
	{
		if (g_files[i].dir == cur)
		{
			ui_pause_error("Directory is not empty");
			return;
		}
	}

	dir_full_path(cur, path, MAX_PATH);
	x_strncpy(msg, "Delete directory ", SCR_COLS);
	x_strncat(msg, path, SCR_COLS - 8);
	x_strncat(msg, "? (Y/N)", SCR_COLS);
	if (!ui_prompt_yn(msg)) return;

	if (!dos_rmdir(path))
	{
		ui_pause_error("Cannot remove directory");
		return;
	}

	/* Remove g_dirs[cur] and fix up parent/dir indices above cur. */
	for (i = cur; i + 1 < g_dir_count; i = i + 1) g_dirs[i] = g_dirs[i + 1];
	g_dir_count = g_dir_count - 1;
	for (i = 0; i < g_dir_count; i = i + 1)
	{
		if (g_dirs[i].parent > cur) g_dirs[i].parent = (short)(g_dirs[i].parent - 1);
	}
	for (i = 0; i < g_file_count; i = i + 1)
	{
		if (g_files[i].dir > cur) g_files[i].dir = (short)(g_files[i].dir - 1);
	}
	rebuild_tree_order();
	if (g_dir_cur >= g_dir_count) g_dir_cur = g_dir_count - 1;
	dos_disk_free(g_drive + 1, &g_disk_free);
	recompute_stats();
	rebuild_view_list();
	clamp_cursors();
}

void op_renamedir(void)
{
	int cur = cur_dir_index();
	char name[16];
	char old_path[MAX_PATH];
	char par_path[MAX_PATH];
	char new_path[MAX_PATH];

	if (cur == 0)
	{
		ui_pause_error("Cannot rename root directory");
		return;
	}
	x_strcpy(name, g_dirs[cur].name);
	if (!ui_prompt_line("RENAME directory to:", name, 12) || name[0] == 0) return;
	x_strupper(name);
	if (x_stricmp(name, g_dirs[cur].name) == 0) return;

	dir_full_path(cur, old_path, MAX_PATH);
	dir_full_path(g_dirs[cur].parent, par_path, MAX_PATH);
	join_path_file(par_path, name, new_path, MAX_PATH);
	if (!dos_rename(old_path, new_path))
	{
		ui_pause_error("Cannot rename directory");
		return;
	}
	x_strncpy(g_dirs[cur].name, name, 13);
	rebuild_tree_order();
	g_dir_cur = g_dirs[cur].tree_pos;
	clamp_cursors();
}

/* ---- Filespec, Log, Available, Sort, Attr-Tag ---- */

void op_filespec(void)
{
	char spec[16];
	x_strcpy(spec, g_filespec);
	if (!ui_prompt_line("FILESPEC (ENTER for *.*):", spec, 12)) return;
	if (spec[0] == 0) x_strcpy(spec, "*.*");
	x_strupper(spec);
	x_strcpy(g_filespec, spec);
	apply_filespec();
	recompute_stats();
	rebuild_view_list();
	g_file_cur = 0;
	g_file_top = 0;
	clamp_cursors();
}

void op_log_disk(void)
{
	char in[8];
	int drv;
	char prev_path[MAX_PATH];

	in[0] = (char)('A' + g_drive);
	in[1] = 0;
	if (!ui_prompt_line("LOG disk drive (A-Z):", in, 3)) return;
	if (in[0] == 0) drv = g_drive;
	else
	{
		char c = x_upper(in[0]);
		if (c < 'A' || c > 'Z')
		{
			ui_pause_error("Invalid drive letter");
			return;
		}
		drv = c - 'A';
	}

	dir_full_path(cur_dir_index(), prev_path, MAX_PATH);
	if (!scan_drive(drv, drv == g_drive ? prev_path : ""))
	{
		dos_set_drive(g_drive);
		ui_pause_error("Drive not available");
		return;
	}
	g_mode = MODE_DIR;
}

void op_available(void)
{
	char in[8];
	char msg[SCR_COLS];
	char num[16];
	unsigned long bytes = 0;
	int drv;

	in[0] = (char)('A' + g_drive);
	in[1] = 0;
	if (!ui_prompt_line("AVAILABLE space on drive (A-Z):", in, 3) || in[0] == 0) return;
	drv = x_upper(in[0]) - 'A';
	if (drv < 0 || drv > 25 || !dos_disk_free(drv + 1, &bytes))
	{
		ui_pause_error("Invalid drive");
		return;
	}
	fmt_u32_commas(bytes, num);
	msg[0] = (char)('A' + drv);
	msg[1] = ':';
	msg[2] = ' ';
	msg[3] = 0;
	x_strcat(msg, num);
	x_strcat(msg, " bytes available - press any key");
	draw_status_msg(msg, 0);
	kb_read();
}

void op_sort_files(void)
{
	int k = ui_prompt_key("SORT files by: (N)ame (E)xt (D)ate (S)ize (O)rder reverse (ESC)");
	if (k == 'N') g_sort_by = SORT_NAME;
	else if (k == 'E') g_sort_by = SORT_EXT;
	else if (k == 'D') g_sort_by = SORT_DATE;
	else if (k == 'S') g_sort_by = SORT_SIZE;
	else if (k == 'O') g_sort_rev = !g_sort_rev;
	else return;
	rebuild_view_list();
	g_file_cur = 0;
	g_file_top = 0;
	clamp_cursors();
}

void op_attr_tag(int set_tag, int whole_disk)
{
	char expr[16];
	expr[0] = 0;
	if (!ui_prompt_line(set_tag ? "ALT-TAG by attributes (+/- R A H S):" : "ALT-UNTAG by attributes (+/- R A H S):",
	                    expr, 12) ||
	    expr[0] == 0)
	{
		return;
	}
	tag_by_attr(expr, set_tag, whole_disk);
	if (g_mode == MODE_TAGGED)
	{
		rebuild_view_list();
		clamp_cursors();
	}
}

/* ---- eXecute command or highlighted program ---- */

static int ends_with_ci(const char* s, const char* suffix)
{
	int ls = x_strlen(s);
	int le = x_strlen(suffix);
	if (ls < le) return 0;
	return x_stricmp(s + ls - le, suffix) == 0;
}

void op_execute(void)
{
	char cmd[64];
	char prog[MAX_PATH];
	char tail[80];
	char cur_path[MAX_PATH];
	int fi;
	int i;
	int ok = 0;

	cmd[0] = 0;
	if (g_mode != MODE_DIR && (fi = cur_file_index()) >= 0)
	{
		if (ends_with_ci(g_files[fi].name, ".COM") || ends_with_ci(g_files[fi].name, ".EXE"))
		{
			x_strcpy(cmd, g_files[fi].name);
		}
	}
	if (!ui_prompt_line("EXECUTE program or DOS command:", cmd, 56) || cmd[0] == 0) return;

	if (g_mode != MODE_DIR && (fi = cur_file_index()) >= 0) dir_full_path(g_files[fi].dir, cur_path, MAX_PATH);
	else dir_full_path(cur_dir_index(), cur_path, MAX_PATH);

	/* Restore console screen and set DOS directory for the child process. */
	video_restore();
	dos_set_drive(g_drive);
	dos_chdir(cur_path);

	/* Split first token as program name and remainder as argument tail. */
	i = 0;
	while (cmd[i] == ' ') i = i + 1;
	{
		int p = 0;
		while (cmd[i] != 0 && cmd[i] != ' ' && p < MAX_PATH - 5)
		{
			prog[p] = cmd[i];
			p = p + 1;
			i = i + 1;
		}
		prog[p] = 0;
	}
	{
		int tlen = x_strlen(cmd + i);
		if (tlen > 75) tlen = 75;
		tail[0] = (char)tlen;
		x_memcpy(tail + 1, cmd + i, tlen);
		tail[1 + tlen] = 13;
		tail[2 + tlen] = 0;
	}

	/* Try direct EXEC for .COM/.EXE, then fall back to COMMAND.COM /C. */
	if (ends_with_ci(prog, ".COM") || ends_with_ci(prog, ".EXE"))
	{
		ok = dos_exec(prog, tail);
	}
	else
	{
		char try_prog[MAX_PATH];
		x_strcpy(try_prog, prog);
		x_strcat(try_prog, ".COM");
		ok = dos_exec(try_prog, tail);
		if (!ok)
		{
			x_strcpy(try_prog, prog);
			x_strcat(try_prog, ".EXE");
			ok = dos_exec(try_prog, tail);
		}
		if (!ok)
		{
			char comspec[MAX_PATH];
			char ctail[80];
			int clen;
			dos_get_comspec(comspec, MAX_PATH);
			x_strcpy(ctail + 1, "/C ");
			x_strncpy(ctail + 4, cmd, 72);
			clen = x_strlen(ctail + 1);
			ctail[0] = (char)clen;
			ctail[1 + clen] = 13;
			ctail[2 + clen] = 0;
			ok = dos_exec(comspec, ctail);
		}
	}

	/* Pause so user can read child output, then return to XTree. */
	{
		const char* done_msg = ok ? "\r\nPress any key to return to XTree..."
		                          : "\r\nCannot execute command. Press any key...";
		int k = 0;
		while (done_msg[k] != 0)
		{
			__int21(0x0200, 0, 0, done_msg[k]);
			k = k + 1;
		}
		kb_read();
	}

	dos_set_dta(&g_dta);
	scr_cursor_hide();
	refresh_current_drive();
}

/* ---- Built-in Text & Hex File Viewer (sliding 4 KiB window) ---- */

static unsigned long view_buf_off;
static int view_buf_len;

static void view_load_window(int handle, unsigned long offset)
{
	int got;
	dos_seek(handle, offset, 0);
	got = dos_read(handle, g_io_buf, IO_BUFSIZE);
	view_buf_off = offset;
	view_buf_len = got > 0 ? got : 0;
}

static int view_byte(int handle, unsigned long offset)
{
	if (offset < view_buf_off || offset >= view_buf_off + (unsigned long)view_buf_len)
	{
		unsigned long aligned = offset & ~511UL;
		view_load_window(handle, aligned);
	}
	if (offset < view_buf_off || offset >= view_buf_off + (unsigned long)view_buf_len) return -1;
	return g_io_buf[(int)(offset - view_buf_off)];
}

static void fmt_hex8(unsigned long v, char* out)
{
	static const char hex[] = "0123456789ABCDEF";
	int i;
	for (i = 7; i >= 0; i = i - 1)
	{
		out[i] = hex[(int)(v & 15)];
		v = v >> 4;
	}
	out[8] = 0;
}

static void fmt_hex2(unsigned char v, char* out)
{
	static const char hex[] = "0123456789ABCDEF";
	out[0] = hex[(v >> 4) & 15];
	out[1] = hex[v & 15];
	out[2] = 0;
}

static unsigned long text_next_line(int handle, unsigned long pos, unsigned long fsize)
{
	int col = 0;
	while (pos < fsize)
	{
		int c = view_byte(handle, pos);
		if (c < 0) break;
		pos = pos + 1;
		if (c == '\n') break;
		if (c == '\r')
		{
			if (pos < fsize && view_byte(handle, pos) == '\n') pos = pos + 1;
			break;
		}
		if (c == '\t') col = (col + 8) & ~7;
		else col = col + 1;
		if (col >= SCR_COLS) break;
	}
	return pos;
}

static unsigned long text_prev_line(int handle, unsigned long pos)
{
	unsigned long start;
	unsigned long scan;
	unsigned long prev;
	if (pos == 0) return 0;
	start = pos > 256 ? pos - 256 : 0;
	if (start > 0)
	{
		/* Move to start of a full line after `start` */
		while (start < pos)
		{
			int c = view_byte(handle, start);
			start = start + 1;
			if (c == '\n') break;
		}
		if (start >= pos) start = pos > SCR_COLS ? pos - SCR_COLS : 0;
	}
	prev = start;
	scan = start;
	while (scan < pos)
	{
		prev = scan;
		scan = text_next_line(handle, scan, pos);
		if (scan <= prev) break;
	}
	return prev;
}

static int view_search(int handle, unsigned long fsize, unsigned long from, const char* needle, unsigned long* found)
{
	int nlen = x_strlen(needle);
	unsigned long pos = from;
	int i;

	if (nlen <= 0 || from >= fsize) return 0;
	while (pos + (unsigned long)nlen <= fsize)
	{
		int c = view_byte(handle, pos);
		if (c < 0) break;
		if (x_upper((char)c) == x_upper(needle[0]))
		{
			int match = 1;
			for (i = 1; i < nlen; i = i + 1)
			{
				int b = view_byte(handle, pos + (unsigned long)i);
				if (b < 0 || x_upper((char)b) != x_upper(needle[i]))
				{
					match = 0;
					break;
				}
			}
			if (match)
			{
				*found = pos;
				return 1;
			}
		}
		pos = pos + 1;
		if ((pos & 0x3ff) == 0 && kb_check_cancel()) return 0;
	}
	return 0;
}

void op_view_file(void)
{
	int fi = cur_file_index();
	char path[MAX_PATH];
	char search_str[32];
	char num[16];
	char hex8[10];
	char hex2[4];
	int handle;
	unsigned long fsize;
	unsigned long top = 0;
	int hex_mode = 0;
	int key;
	int ch;
	int sc;
	int row;

	if (fi < 0) return;
	file_full_path(fi, path, MAX_PATH);
	handle = dos_open(path, 0);
	if (handle < 0)
	{
		ui_pause_error("Cannot open file");
		return;
	}
	fsize = g_files[fi].size;
	view_buf_off = 0;
	view_buf_len = 0;
	search_str[0] = 0;

	for (;;)
	{
		/* Top header row */
		scr_row_clear(g_att_sel);
		scr_row_str(1, "VIEW:", g_att_sel, 5);
		scr_row_str(7, path, g_att_sel, 40);
		fmt_u32_commas(fsize, num);
		scr_row_str(48, "Size:", g_att_sel, 5);
		scr_row_str(54, num, g_att_sel, 11);
		fmt_hex8(top, hex8);
		scr_row_str(66, hex8, g_att_sel, 8);
		scr_row_str(75, hex_mode ? "[HEX]" : "[TXT]", g_att_sel, 5);
		scr_row_flush(0);

		if (hex_mode)
		{
			for (row = 0; row < 23; row = row + 1)
			{
				unsigned long off = top + (unsigned long)row * 16UL;
				scr_row_clear(g_att_text);
				if (off < fsize)
				{
					int col;
					fmt_hex8(off, hex8);
					scr_row_str(0, hex8, g_att_dim, 8);
					scr_row_put(8, ':', g_att_frame);
					for (col = 0; col < 16; col = col + 1)
					{
						if (off + (unsigned long)col < fsize)
						{
							int b = view_byte(handle, off + (unsigned long)col);
							int hx = 10 + col * 3 + (col >= 8 ? 2 : 0);
							fmt_hex2((unsigned char)b, hex2);
							scr_row_str(hx, hex2, g_att_bright, 2);
							scr_row_put(62 + col, (b >= 32 && b < 127) ? (unsigned char)b : '.', g_att_text);
						}
					}
					if (off + 8UL < fsize) scr_row_put(34, '-', g_att_frame);
				}
				scr_row_flush(1 + row);
			}
		}
		else
		{
			unsigned long pos = top;
			for (row = 0; row < 23; row = row + 1)
			{
				int col = 0;
				scr_row_clear(g_att_text);
				while (pos < fsize && col < SCR_COLS)
				{
					int c = view_byte(handle, pos);
					if (c < 0) break;
					pos = pos + 1;
					if (c == '\n') break;
					if (c == '\r')
					{
						if (pos < fsize && view_byte(handle, pos) == '\n') pos = pos + 1;
						break;
					}
					if (c == '\t')
					{
						col = (col + 8) & ~7;
					}
					else
					{
						unsigned char outc = (c >= 32 && c < 127) ? (unsigned char)c : '.';
						unsigned char att = (c >= 32 && c < 127) ? g_att_text : g_att_dim;
						scr_row_put(col, outc, att);
						col = col + 1;
					}
				}
				scr_row_flush(1 + row);
			}
		}

		scr_row_clear(g_att_frame);
		scr_row_str(1, "Arrows/PgUp/PgDn/Home/End   H Hex/Text   / Search   N Next   ESC/ENTER Return", g_att_bright,
		            SCR_COLS - 2);
		scr_row_flush(24);

		key = kb_read();
		ch = x_upper((char)(key & 0xff));
		sc = (key >> 8) & 0xff;

		if (ch == 27 || ch == 13 || sc == SCAN_F3) break;
		if (ch == 'H')
		{
			hex_mode = !hex_mode;
			if (hex_mode) top = top & ~15UL;
		}
		else if (ch == '/' || ch == 'S')
		{
			unsigned long hit = 0;
			if (ui_prompt_line("Search text:", search_str, 30) && search_str[0] != 0)
			{
				if (view_search(handle, fsize, top, search_str, &hit))
				{
					top = hex_mode ? (hit & ~15UL) : hit;
				}
				else
				{
					ui_pause_error("Text not found");
				}
			}
		}
		else if (ch == 'N' && search_str[0] != 0)
		{
			unsigned long hit = 0;
			if (view_search(handle, fsize, top + 1, search_str, &hit))
			{
				top = hex_mode ? (hit & ~15UL) : hit;
			}
			else
			{
				ui_pause_error("No further match");
			}
		}
		else if (sc == SCAN_HOME)
		{
			top = 0;
		}
		else if (sc == SCAN_END)
		{
			if (hex_mode)
			{
				top = fsize > 23UL * 16UL ? ((fsize - 23UL * 16UL) & ~15UL) : 0;
			}
			else
			{
				unsigned long p = fsize;
				int back;
				for (back = 0; back < 22 && p > 0; back = back + 1) p = text_prev_line(handle, p);
				top = p;
			}
		}
		else if (sc == SCAN_DOWN)
		{
			if (hex_mode)
			{
				if (top + 16UL < fsize) top = top + 16UL;
			}
			else
			{
				unsigned long nxt = text_next_line(handle, top, fsize);
				if (nxt < fsize) top = nxt;
			}
		}
		else if (sc == SCAN_UP)
		{
			if (hex_mode)
			{
				top = top >= 16UL ? top - 16UL : 0;
			}
			else
			{
				top = text_prev_line(handle, top);
			}
		}
		else if (sc == SCAN_PGDN)
		{
			if (hex_mode)
			{
				if (top + 22UL * 16UL < fsize) top = top + 22UL * 16UL;
			}
			else
			{
				int step;
				for (step = 0; step < 22; step = step + 1)
				{
					unsigned long nxt = text_next_line(handle, top, fsize);
					if (nxt >= fsize) break;
					top = nxt;
				}
			}
		}
		else if (sc == SCAN_PGUP)
		{
			if (hex_mode)
			{
				top = top >= 22UL * 16UL ? top - 22UL * 16UL : 0;
			}
			else
			{
				int step;
				for (step = 0; step < 22 && top > 0; step = step + 1) top = text_prev_line(handle, top);
			}
		}
	}

	dos_close(handle);
}
