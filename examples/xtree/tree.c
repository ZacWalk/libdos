/* xtree clone by Zac Walker. 1991 C programing assignment at QUT
 *
 * Disk scanner, directory tree ordering, wildcard matcher, sorting, tagging
 * and disk/directory statistics for XTree. All tree walks are iterative so
 * stack depth stays tiny on an 8088.
 */

#include "xtree.h"

/* ---- path reconstruction ---- */

void dir_full_path(int dir_idx, char* out, int cap)
{
	short chain[MAX_DEPTH + 2];
	int count = 0;
	int cur = dir_idx;
	int pos = 0;
	int i;

	if (cap < 4)
	{
		if (cap > 0) out[0] = 0;
		return;
	}
	out[pos] = (char)('A' + g_drive);
	pos = pos + 1;
	out[pos] = ':';
	pos = pos + 1;
	out[pos] = '\\';
	pos = pos + 1;
	out[pos] = 0;

	if (dir_idx <= 0 || dir_idx >= g_dir_count) return;

	while (cur > 0 && count < MAX_DEPTH + 1)
	{
		chain[count] = (short)cur;
		count = count + 1;
		cur = g_dirs[cur].parent;
	}

	for (i = count - 1; i >= 0; i = i - 1)
	{
		const char* name = g_dirs[chain[i]].name;
		int j = 0;
		if (i < count - 1 && pos < cap - 1)
		{
			out[pos] = '\\';
			pos = pos + 1;
		}
		while (name[j] != 0 && pos < cap - 1)
		{
			out[pos] = name[j];
			pos = pos + 1;
			j = j + 1;
		}
	}
	out[pos] = 0;
}

void file_full_path(int file_idx, char* out, int cap)
{
	int len;
	if (file_idx < 0 || file_idx >= g_file_count)
	{
		if (cap > 0) out[0] = 0;
		return;
	}
	dir_full_path(g_files[file_idx].dir, out, cap);
	len = x_strlen(out);
	if (len > 0 && out[len - 1] != '\\' && len < cap - 1)
	{
		out[len] = '\\';
		len = len + 1;
		out[len] = 0;
	}
	x_strncpy(out + len, g_files[file_idx].name, cap - len);
}

int cur_dir_index(void)
{
	if (g_dir_count <= 0) return 0;
	if (g_dir_cur < 0) g_dir_cur = 0;
	if (g_dir_cur >= g_dir_count) g_dir_cur = g_dir_count - 1;
	return g_tree_order[g_dir_cur];
}

int cur_file_index(void)
{
	if (g_view_count <= 0) return -1;
	if (g_file_cur < 0) g_file_cur = 0;
	if (g_file_cur >= g_view_count) g_file_cur = g_view_count - 1;
	return g_view_files[g_file_cur];
}

/* ---- DOS 8.3 wildcard matcher ---- */

static void split_83(const char* name, char* base, char* ext)
{
	int i = 0;
	int b = 0;
	int e = 0;
	int dot = -1;

	for (i = 0; name[i] != 0; i = i + 1)
	{
		if (name[i] == '.') dot = i;
	}
	if (dot < 0)
	{
		for (i = 0; name[i] != 0 && b < 8; i = i + 1)
		{
			base[b] = x_upper(name[i]);
			b = b + 1;
		}
	}
	else
	{
		for (i = 0; i < dot && b < 8; i = i + 1)
		{
			base[b] = x_upper(name[i]);
			b = b + 1;
		}
		for (i = dot + 1; name[i] != 0 && e < 3; i = i + 1)
		{
			ext[e] = x_upper(name[i]);
			e = e + 1;
		}
	}
	base[b] = 0;
	ext[e] = 0;
}

static int match_part(const char* text, const char* pat)
{
	int ti = 0;
	int pi = 0;

	while (pat[pi] != 0)
	{
		if (pat[pi] == '*') return 1;
		if (pat[pi] == '?')
		{
			if (text[ti] != 0) ti = ti + 1;
			pi = pi + 1;
		}
		else
		{
			if (text[ti] != pat[pi]) return 0;
			ti = ti + 1;
			pi = pi + 1;
		}
	}
	return text[ti] == 0;
}

int match_filespec(const char* name, const char* spec)
{
	char nb[9];
	char ne[4];
	char pb[9];
	char pe[4];
	int has_dot = 0;
	int i;

	if (spec[0] == 0 || (spec[0] == '*' && spec[1] == 0) ||
	    (spec[0] == '*' && spec[1] == '.' && spec[2] == '*' && spec[3] == 0))
	{
		return 1;
	}
	for (i = 0; spec[i] != 0; i = i + 1)
	{
		if (spec[i] == '.') has_dot = 1;
	}
	split_83(name, nb, ne);
	split_83(spec, pb, pe);
	if (!match_part(nb, pb)) return 0;
	if (!has_dot) return ne[0] == 0;
	return match_part(ne, pe);
}

void apply_filespec(void)
{
	int i;
	for (i = 0; i < g_file_count; i = i + 1)
	{
		if (match_filespec(g_files[i].name, g_filespec))
			g_files[i].flags = (unsigned char)(g_files[i].flags | FFLAG_MATCH);
		else g_files[i].flags = (unsigned char)(g_files[i].flags & ~FFLAG_MATCH);
	}
}

/* ---- tree ordering (iterative alphabetical DFS) ---- */

static void insert_child_sorted(int parent, int child)
{
	short* link = &g_dirs[parent].first_child;
	while (*link >= 0)
	{
		if (x_stricmp(g_dirs[child].name, g_dirs[*link].name) < 0) break;
		link = &g_dirs[*link].next_sibling;
	}
	g_dirs[child].next_sibling = *link;
	*link = (short)child;
}

void rebuild_tree_order(void)
{
	short stack[MAX_DEPTH + 4];
	unsigned char state[MAX_DEPTH + 4];
	int sp = 0;
	int out = 0;
	int i;

	if (g_dir_count <= 0) return;

	for (i = 0; i < g_dir_count; i = i + 1)
	{
		g_dirs[i].first_child = -1;
		g_dirs[i].next_sibling = -1;
	}
	for (i = 1; i < g_dir_count; i = i + 1)
	{
		int p = g_dirs[i].parent;
		if (p >= 0 && p < g_dir_count) insert_child_sorted(p, i);
	}

	stack[0] = 0;
	state[0] = 0;
	sp = 1;

	while (sp > 0)
	{
		int d = stack[sp - 1];
		if (state[sp - 1] == 0)
		{
			g_dirs[d].tree_pos = (short)out;
			g_tree_order[out] = (short)d;
			out = out + 1;
			state[sp - 1] = 1;
			if (g_dirs[d].first_child >= 0 && sp < MAX_DEPTH + 3)
			{
				stack[sp] = g_dirs[d].first_child;
				state[sp] = 0;
				sp = sp + 1;
			}
		}
		else
		{
			int sib = g_dirs[d].next_sibling;
			g_dirs[d].subtree_end = (short)(out - 1);
			sp = sp - 1;
			if (sib >= 0 && sp < MAX_DEPTH + 3)
			{
				stack[sp] = (short)sib;
				state[sp] = 0;
				sp = sp + 1;
			}
		}
	}
}

/* ---- statistics ---- */

void recompute_stats(void)
{
	int cur = cur_dir_index();
	int i;

	x_memset(&g_disk_stats, 0, sizeof(g_disk_stats));
	x_memset(&g_dir_stats, 0, sizeof(g_dir_stats));

	for (i = 0; i < g_file_count; i = i + 1)
	{
		unsigned long sz = g_files[i].size;
		unsigned char fl = g_files[i].flags;

		g_disk_stats.total_files = g_disk_stats.total_files + 1;
		g_disk_stats.total_bytes = g_disk_stats.total_bytes + sz;
		if ((fl & FFLAG_MATCH) != 0)
		{
			g_disk_stats.match_files = g_disk_stats.match_files + 1;
			g_disk_stats.match_bytes = g_disk_stats.match_bytes + sz;
			if ((fl & FFLAG_TAG) != 0)
			{
				g_disk_stats.tag_files = g_disk_stats.tag_files + 1;
				g_disk_stats.tag_bytes = g_disk_stats.tag_bytes + sz;
			}
		}

		if (g_files[i].dir == cur)
		{
			g_dir_stats.total_files = g_dir_stats.total_files + 1;
			g_dir_stats.total_bytes = g_dir_stats.total_bytes + sz;
			if ((fl & FFLAG_MATCH) != 0)
			{
				g_dir_stats.match_files = g_dir_stats.match_files + 1;
				g_dir_stats.match_bytes = g_dir_stats.match_bytes + sz;
				if ((fl & FFLAG_TAG) != 0)
				{
					g_dir_stats.tag_files = g_dir_stats.tag_files + 1;
					g_dir_stats.tag_bytes = g_dir_stats.tag_bytes + sz;
				}
			}
		}
	}
}

/* ---- file view builder and Shell sort ---- */

static const char* ext_of(const char* name)
{
	const char* p = name;
	while (*p != 0 && *p != '.') p = p + 1;
	if (*p == '.') return p + 1;
	return p;
}

static int compare_files(int ia, int ib)
{
	const struct FileEntry* a = &g_files[ia];
	const struct FileEntry* b = &g_files[ib];
	int cmp = 0;

	if (g_sort_by == SORT_EXT)
	{
		cmp = x_stricmp(ext_of(a->name), ext_of(b->name));
		if (cmp == 0) cmp = x_stricmp(a->name, b->name);
	}
	else if (g_sort_by == SORT_DATE)
	{
		/* Classic XTree: newest first */
		if (a->date != b->date) cmp = a->date > b->date ? -1 : 1;
		else if (a->time != b->time) cmp = a->time > b->time ? -1 : 1;
		else cmp = x_stricmp(a->name, b->name);
	}
	else if (g_sort_by == SORT_SIZE)
	{
		/* Classic XTree: largest first */
		if (a->size != b->size) cmp = a->size > b->size ? -1 : 1;
		else cmp = x_stricmp(a->name, b->name);
	}
	else
	{
		cmp = x_stricmp(a->name, b->name);
	}

	if (cmp == 0 && a->dir != b->dir) cmp = g_dirs[a->dir].tree_pos - g_dirs[b->dir].tree_pos;
	if (g_sort_rev) cmp = -cmp;
	return cmp;
}

static void sort_view_files(void)
{
	int gap;
	int i;
	int j;
	short key;

	for (gap = g_view_count / 2; gap > 0; gap = gap / 2)
	{
		for (i = gap; i < g_view_count; i = i + 1)
		{
			key = g_view_files[i];
			j = i;
			while (j >= gap && compare_files(g_view_files[j - gap], key) > 0)
			{
				g_view_files[j] = g_view_files[j - gap];
				j = j - gap;
			}
			g_view_files[j] = key;
		}
	}
}

void rebuild_view_list(void)
{
	int cur = cur_dir_index();
	int lo = g_dirs[cur].tree_pos;
	int hi = g_dirs[cur].subtree_end;
	int i;

	g_view_count = 0;
	for (i = 0; i < g_file_count; i = i + 1)
	{
		if ((g_files[i].flags & FFLAG_MATCH) == 0) continue;
		if (g_mode == MODE_SHOWALL)
		{
			g_view_files[g_view_count] = (short)i;
			g_view_count = g_view_count + 1;
		}
		else if (g_mode == MODE_TAGGED)
		{
			if ((g_files[i].flags & FFLAG_TAG) != 0)
			{
				g_view_files[g_view_count] = (short)i;
				g_view_count = g_view_count + 1;
			}
		}
		else if (g_mode == MODE_BRANCH)
		{
			int tp = g_dirs[g_files[i].dir].tree_pos;
			if (tp >= lo && tp <= hi)
			{
				g_view_files[g_view_count] = (short)i;
				g_view_count = g_view_count + 1;
			}
		}
		else
		{
			if (g_files[i].dir == cur)
			{
				g_view_files[g_view_count] = (short)i;
				g_view_count = g_view_count + 1;
			}
		}
	}
	sort_view_files();
}

/* ---- tagging helpers ---- */

void tag_scope(int set_tag, int whole_disk)
{
	int cur = cur_dir_index();
	int i;

	if (whole_disk || g_mode == MODE_SHOWALL || g_mode == MODE_TAGGED)
	{
		for (i = 0; i < g_file_count; i = i + 1)
		{
			if ((g_files[i].flags & FFLAG_MATCH) == 0) continue;
			if (set_tag) g_files[i].flags = (unsigned char)(g_files[i].flags | FFLAG_TAG);
			else g_files[i].flags = (unsigned char)(g_files[i].flags & ~FFLAG_TAG);
		}
	}
	else if (g_mode == MODE_BRANCH)
	{
		int lo = g_dirs[cur].tree_pos;
		int hi = g_dirs[cur].subtree_end;
		for (i = 0; i < g_file_count; i = i + 1)
		{
			int tp;
			if ((g_files[i].flags & FFLAG_MATCH) == 0) continue;
			tp = g_dirs[g_files[i].dir].tree_pos;
			if (tp < lo || tp > hi) continue;
			if (set_tag) g_files[i].flags = (unsigned char)(g_files[i].flags | FFLAG_TAG);
			else g_files[i].flags = (unsigned char)(g_files[i].flags & ~FFLAG_TAG);
		}
	}
	else
	{
		for (i = 0; i < g_file_count; i = i + 1)
		{
			if (g_files[i].dir != cur || (g_files[i].flags & FFLAG_MATCH) == 0) continue;
			if (set_tag) g_files[i].flags = (unsigned char)(g_files[i].flags | FFLAG_TAG);
			else g_files[i].flags = (unsigned char)(g_files[i].flags & ~FFLAG_TAG);
		}
	}
	recompute_stats();
}

void tag_by_attr(const char* expr, int set_tag, int whole_disk)
{
	unsigned char req_on = 0;
	unsigned char req_off = 0;
	int sign = 1;
	int i = 0;
	int cur = cur_dir_index();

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
				if (sign) req_on = (unsigned char)(req_on | bit);
				else req_off = (unsigned char)(req_off | bit);
			}
		}
		i = i + 1;
	}
	if (req_on == 0 && req_off == 0) return;

	for (i = 0; i < g_file_count; i = i + 1)
	{
		unsigned char a = g_files[i].attr;
		if ((g_files[i].flags & FFLAG_MATCH) == 0) continue;
		if (!whole_disk && g_mode != MODE_SHOWALL && g_mode != MODE_TAGGED)
		{
			if (g_mode == MODE_BRANCH)
			{
				int tp = g_dirs[g_files[i].dir].tree_pos;
				if (tp < g_dirs[cur].tree_pos || tp > g_dirs[cur].subtree_end) continue;
			}
			else if (g_files[i].dir != cur)
			{
				continue;
			}
		}
		if ((a & req_on) == req_on && (a & req_off) == 0)
		{
			if (set_tag) g_files[i].flags = (unsigned char)(g_files[i].flags | FFLAG_TAG);
			else g_files[i].flags = (unsigned char)(g_files[i].flags & ~FFLAG_TAG);
		}
	}
	recompute_stats();
}

void invert_tags_view(void)
{
	int i;
	for (i = 0; i < g_view_count; i = i + 1)
	{
		int f = g_view_files[i];
		g_files[f].flags = (unsigned char)(g_files[f].flags ^ FFLAG_TAG);
	}
	recompute_stats();
}

void remove_file_entry(int file_idx)
{
	int i;
	if (file_idx < 0 || file_idx >= g_file_count) return;
	for (i = file_idx; i + 1 < g_file_count; i = i + 1)
	{
		g_files[i] = g_files[i + 1];
	}
	g_file_count = g_file_count - 1;
}

int find_dir_by_path(const char* path)
{
	char full[MAX_PATH];
	char wanted[MAX_PATH];
	int len;
	int i;

	x_strncpy(wanted, path, MAX_PATH);
	x_strupper(wanted);
	len = x_strlen(wanted);
	while (len > 3 && wanted[len - 1] == '\\')
	{
		wanted[len - 1] = 0;
		len = len - 1;
	}
	for (i = 0; i < g_dir_count; i = i + 1)
	{
		dir_full_path(g_tree_order[i], full, MAX_PATH);
		if (x_stricmp(full, wanted) == 0) return i;
	}
	return -1;
}

/* ---- iterative disk scanner (BFS over g_dirs[], single DTA, O(1) stack) ---- */

int scan_drive(int drive, const char* start_subdir)
{
	char pattern[MAX_PATH + 8];
	char msg[SCR_COLS];
	int idx;
	int cancelled = 0;

	if (!dos_set_drive(drive)) return 0;
	if (!dos_disk_free(drive + 1, &g_disk_free)) return 0;

	g_drive = drive;
	dos_get_volume_label(drive, g_vol_label);

	g_dir_count = 1;
	g_file_count = 0;
	g_dirs_truncated = 0;
	g_files_truncated = 0;

	x_strcpy(g_dirs[0].name, "\\");
	g_dirs[0].parent = -1;
	g_dirs[0].first_child = -1;
	g_dirs[0].next_sibling = -1;
	g_dirs[0].depth = 0;
	g_dirs[0].tree_pos = 0;
	g_dirs[0].subtree_end = 0;

	for (idx = 0; idx < g_dir_count && !cancelled; idx = idx + 1)
	{
		int len;
		dir_full_path(idx, pattern, MAX_PATH);
		if ((idx & 3) == 0)
		{
			x_strncpy(msg, "Logging ", SCR_COLS);
			x_strncat(msg, pattern, SCR_COLS);
			draw_status_msg(msg, 0);
			if (kb_check_cancel())
			{
				cancelled = 1;
				break;
			}
		}

		len = x_strlen(pattern);
		if (len > 0 && pattern[len - 1] != '\\')
		{
			pattern[len] = '\\';
			len = len + 1;
		}
		x_strcpy(pattern + len, "*.*");

		if (!dos_find_first(pattern, ATTR_ALL)) continue;
		for (;;)
		{
			if ((g_dta.attr & ATTR_VOL) == 0 &&
			    !(g_dta.name[0] == '.' && (g_dta.name[1] == 0 || (g_dta.name[1] == '.' && g_dta.name[2] == 0))))
			{
				if ((g_dta.attr & ATTR_DIR) != 0)
				{
					if (g_dir_count < MAX_DIRS && g_dirs[idx].depth < MAX_DEPTH)
					{
						struct DirEntry* d = &g_dirs[g_dir_count];
						x_strncpy(d->name, g_dta.name, 13);
						x_strupper(d->name);
						d->parent = (short)idx;
						d->depth = (unsigned char)(g_dirs[idx].depth + 1);
						g_dir_count = g_dir_count + 1;
					}
					else
					{
						g_dirs_truncated = 1;
					}
				}
				else
				{
					if (g_file_count < MAX_FILES)
					{
						struct FileEntry* f = &g_files[g_file_count];
						x_strncpy(f->name, g_dta.name, 13);
						x_strupper(f->name);
						f->dir = (short)idx;
						f->size = g_dta.size;
						f->date = g_dta.date;
						f->time = g_dta.time;
						f->attr = g_dta.attr;
						f->flags = 0;
						g_file_count = g_file_count + 1;
					}
					else
					{
						g_files_truncated = 1;
					}
				}
			}
			if (!dos_find_next()) break;
		}
	}

	rebuild_tree_order();
	apply_filespec();

	g_dir_cur = 0;
	g_dir_top = 0;
	g_file_cur = 0;
	g_file_top = 0;

	if (start_subdir != (const char*)0 && start_subdir[0] != 0)
	{
		char want[MAX_PATH];
		int found;
		if (start_subdir[1] == ':')
		{
			x_strncpy(want, start_subdir, MAX_PATH);
		}
		else
		{
			want[0] = (char)('A' + g_drive);
			want[1] = ':';
			want[2] = '\\';
			want[3] = 0;
			if (start_subdir[0] == '\\') x_strncpy(want + 2, start_subdir, MAX_PATH - 2);
			else x_strncpy(want + 3, start_subdir, MAX_PATH - 3);
		}
		found = find_dir_by_path(want);
		if (found >= 0) g_dir_cur = found;
	}

	recompute_stats();
	rebuild_view_list();
	clamp_cursors();
	return 1;
}
