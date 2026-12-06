/* xtree clone by Zac Walker. 1991 C programing assignment at QUT
 *
 * 80x25 classic XTree screen renderer, interactive prompts, help screen and
 * system info dialog. Draws one 160-byte row at a time into direct video RAM
 * (MDA B000h or CGA/EGA/VGA B800h) using CP437 box-drawing glyphs.
 */

#include "xtree.h"

#define CH_TL 0xda
#define CH_TR 0xbf
#define CH_BL 0xc0
#define CH_BR 0xd9
#define CH_H 0xc4
#define CH_V 0xb3
#define CH_TT 0xc2
#define CH_BT 0xc1
#define CH_LT 0xc3
#define CH_RT 0xb4
#define CH_CR 0xc5
#define CH_TAG 0x04
#define CH_UP 0x18
#define CH_DN 0x19

/* ---- layout metrics ---- */

static int is_split_mode(void)
{
	return g_mode == MODE_DIR || g_mode == MODE_FILE_NORMAL;
}

int tree_window_rows(void)
{
	int rows;
	if (!is_split_mode()) return 0;
	rows = g_dir_count;
	if (rows < 4) rows = 4;
	if (rows > 11) rows = 11;
	return rows;
}

int file_window_rows(void)
{
	if (!is_split_mode()) return BODY_ROWS;
	return BODY_ROWS - tree_window_rows() - 1;
}

int file_window_cols(void)
{
	if (g_disp_fmt == DISP_1COL) return 1;
	if (g_disp_fmt == DISP_2COL) return 2;
	return 3;
}

void clamp_cursors(void)
{
	int trows = tree_window_rows();
	int frows = file_window_rows();
	int fcols = file_window_cols();
	int page = frows * fcols;

	if (g_dir_count <= 0)
	{
		g_dir_cur = 0;
		g_dir_top = 0;
	}
	else
	{
		if (g_dir_cur < 0) g_dir_cur = 0;
		if (g_dir_cur >= g_dir_count) g_dir_cur = g_dir_count - 1;
		if (trows > 0)
		{
			if (g_dir_cur < g_dir_top) g_dir_top = g_dir_cur;
			if (g_dir_cur >= g_dir_top + trows) g_dir_top = g_dir_cur - trows + 1;
			if (g_dir_top < 0) g_dir_top = 0;
		}
	}

	if (g_view_count <= 0)
	{
		g_file_cur = 0;
		g_file_top = 0;
	}
	else
	{
		if (g_file_cur < 0) g_file_cur = 0;
		if (g_file_cur >= g_view_count) g_file_cur = g_view_count - 1;
		if (page > 0)
		{
			if (g_file_cur < g_file_top) g_file_top = (g_file_cur / frows) * frows;
			if (g_file_cur >= g_file_top + page)
			{
				int col = g_file_cur / frows;
				g_file_top = (col - fcols + 1) * frows;
			}
			if (g_file_top < 0) g_file_top = 0;
		}
	}
}

/* ---- right-hand statistics column (18 rows: BODY_TOP..BODY_BOT) ---- */

static void render_right_cell(int rel_row, unsigned char* left_join, unsigned char* right_join)
{
	const struct Stats* st = (g_mode == MODE_FILE_NORMAL || g_mode == MODE_FILE_EXPANDED) ? &g_dir_stats
	                                                                                      : &g_disk_stats;
	char buf[24];
	char num[16];
	int fi;

	*left_join = CH_V;
	*right_join = CH_V;

	if (rel_row == 0)
	{
		scr_row_str(RIGHT_COL + 1, "FILE:", g_att_dim, 5);
		scr_row_str(RIGHT_COL + 7, g_filespec, g_att_bright, RIGHT_W - 8);
	}
	else if (rel_row == 1 || rel_row == 5)
	{
		scr_row_fill(RIGHT_COL, RIGHT_W, CH_H, g_att_frame);
		*left_join = CH_LT;
		*right_join = CH_RT;
	}
	else if (rel_row == 2)
	{
		buf[0] = (char)('A' + g_drive);
		buf[1] = ':';
		buf[2] = ' ';
		x_strncpy(buf + 3, g_vol_label[0] != 0 ? g_vol_label : "(no label)", 12);
		scr_row_str(RIGHT_COL + 1, "DISK:", g_att_dim, 5);
		scr_row_str(RIGHT_COL + 7, buf, g_att_bright, RIGHT_W - 8);
	}
	else if (rel_row == 3)
	{
		scr_row_str(RIGHT_COL + 2, "Available", g_att_dim, RIGHT_W - 2);
	}
	else if (rel_row == 4)
	{
		scr_row_str(RIGHT_COL + 2, "Bytes:", g_att_text, 6);
		fmt_u32_right(g_disk_free, num, 11);
		scr_row_str(RIGHT_COL + 9, num, g_att_bright, 11);
	}
	else if (rel_row == 6)
	{
		const char* hdr = (g_mode == MODE_FILE_NORMAL || g_mode == MODE_FILE_EXPANDED) ? "DIR Statistics"
		                                                                               : "DISK Statistics";
		scr_row_str(RIGHT_COL + 1, hdr, g_att_hdr, RIGHT_W - 2);
	}
	else if (rel_row == 7)
	{
		scr_row_str(RIGHT_COL + 2, "Total", g_att_dim, RIGHT_W - 2);
	}
	else if (rel_row == 8)
	{
		scr_row_str(RIGHT_COL + 2, "Files:", g_att_text, 6);
		fmt_u32_right((unsigned long)st->total_files, num, 11);
		scr_row_str(RIGHT_COL + 9, num, g_att_bright, 11);
	}
	else if (rel_row == 9)
	{
		scr_row_str(RIGHT_COL + 2, "Bytes:", g_att_text, 6);
		fmt_u32_right(st->total_bytes, num, 11);
		scr_row_str(RIGHT_COL + 9, num, g_att_bright, 11);
	}
	else if (rel_row == 10)
	{
		scr_row_str(RIGHT_COL + 2, "Matching", g_att_dim, RIGHT_W - 2);
	}
	else if (rel_row == 11)
	{
		scr_row_str(RIGHT_COL + 2, "Files:", g_att_text, 6);
		fmt_u32_right((unsigned long)st->match_files, num, 11);
		scr_row_str(RIGHT_COL + 9, num, g_att_bright, 11);
	}
	else if (rel_row == 12)
	{
		scr_row_str(RIGHT_COL + 2, "Bytes:", g_att_text, 6);
		fmt_u32_right(st->match_bytes, num, 11);
		scr_row_str(RIGHT_COL + 9, num, g_att_bright, 11);
	}
	else if (rel_row == 13)
	{
		scr_row_str(RIGHT_COL + 2, "Tagged", g_att_tag, RIGHT_W - 2);
	}
	else if (rel_row == 14)
	{
		scr_row_str(RIGHT_COL + 2, "Files:", g_att_text, 6);
		fmt_u32_right((unsigned long)st->tag_files, num, 11);
		scr_row_str(RIGHT_COL + 9, num, st->tag_files > 0 ? g_att_tag : g_att_bright, 11);
	}
	else if (rel_row == 15)
	{
		scr_row_str(RIGHT_COL + 2, "Bytes:", g_att_text, 6);
		fmt_u32_right(st->tag_bytes, num, 11);
		scr_row_str(RIGHT_COL + 9, num, st->tag_files > 0 ? g_att_tag : g_att_bright, 11);
	}
	else if (rel_row == 16)
	{
		if (g_mode == MODE_DIR)
		{
			const struct DirEntry* d = &g_dirs[cur_dir_index()];
			scr_row_str(RIGHT_COL + 1, "Dir:", g_att_dim, 4);
			scr_row_str(RIGHT_COL + 6, d->name, g_att_bright, RIGHT_W - 7);
		}
		else
		{
			fi = cur_file_index();
			scr_row_str(RIGHT_COL + 1, "File:", g_att_dim, 5);
			if (fi >= 0) scr_row_str(RIGHT_COL + 7, g_files[fi].name, g_att_bright, RIGHT_W - 8);
		}
	}
	else if (rel_row == 17)
	{
		scr_row_str(RIGHT_COL + 2, "Bytes:", g_att_text, 6);
		if (g_mode == MODE_DIR)
		{
			fmt_u32_right(g_dir_stats.total_bytes, num, 11);
		}
		else
		{
			fi = cur_file_index();
			fmt_u32_right(fi >= 0 ? g_files[fi].size : 0, num, 11);
		}
		scr_row_str(RIGHT_COL + 9, num, g_att_bright, 11);
	}
}

/* ---- directory tree row ---- */

static void render_tree_row(int tree_idx)
{
	int dir_idx;
	const struct DirEntry* d;
	unsigned short mask = 0;
	int anc;
	int x = LEFT_COL + 1;
	int lvl;
	int selected;
	unsigned char name_att;

	if (tree_idx < 0 || tree_idx >= g_dir_count) return;
	dir_idx = g_tree_order[tree_idx];
	d = &g_dirs[dir_idx];
	selected = (tree_idx == g_dir_cur);

	/* Record which ancestor depths still have following siblings. */
	anc = d->parent;
	while (anc > 0)
	{
		if (g_dirs[anc].next_sibling >= 0 && g_dirs[anc].depth < 16)
		{
			mask = (unsigned short)(mask | (1u << g_dirs[anc].depth));
		}
		anc = g_dirs[anc].parent;
	}

	if (d->depth == 0)
	{
		name_att = selected ? (g_mode == MODE_DIR ? g_att_sel : g_att_bright) : g_att_text;
		scr_row_put(x, '\\', name_att);
		scr_row_put(x + 1, ' ', name_att);
		return;
	}

	for (lvl = 1; lvl < (int)d->depth && x + 3 < DIV_COL; lvl = lvl + 1)
	{
		if ((mask & (1u << lvl)) != 0) scr_row_put(x, CH_V, g_att_frame);
		x = x + 3;
	}
	if (x + 2 < DIV_COL)
	{
		scr_row_put(x, d->next_sibling >= 0 ? CH_LT : CH_BL, g_att_frame);
		scr_row_put(x + 1, CH_H, g_att_frame);
		scr_row_put(x + 2, CH_H, g_att_frame);
		x = x + 3;
	}

	name_att = selected ? (g_mode == MODE_DIR ? g_att_sel : g_att_bright) : g_att_text;
	scr_row_str(x, d->name, name_att, DIV_COL - x - 1);
}

/* ---- file list row (1, 2 or 3 columns, column-major like XTree) ---- */

static void render_file_entry(int x, int width, int view_idx, int active)
{
	int fi = g_view_files[view_idx];
	const struct FileEntry* f = &g_files[fi];
	int tagged = (f->flags & FFLAG_TAG) != 0;
	int selected = active && (view_idx == g_file_cur);
	unsigned char att = selected ? g_att_sel : (tagged ? g_att_tag : g_att_text);
	unsigned char tag_att = selected ? g_att_sel_tag : g_att_tag;
	char n83[13];
	char sz[14];
	char dt[10];
	char tm[8];
	char at[6];

	scr_row_fill(x, width, ' ', att);
	if (tagged) scr_row_put(x + 1, CH_TAG, tag_att);
	fmt_name_83(f->name, n83);
	scr_row_str(x + 2, n83, att, 12);

	if (g_disp_fmt == DISP_2COL)
	{
		fmt_u32_right(f->size, sz, 7);
		fmt_attr(f->attr, at);
		scr_row_str(x + 15, sz, att, 7);
		scr_row_str(x + 23, at, att, 4);
	}
	else if (g_disp_fmt == DISP_1COL)
	{
		fmt_u32_right(f->size, sz, 11);
		fmt_date(f->date, dt);
		fmt_time(f->time, tm);
		fmt_attr(f->attr, at);
		scr_row_str(x + 16, sz, att, 11);
		scr_row_str(x + 29, dt, att, 8);
		scr_row_str(x + 39, tm, att, 6);
		scr_row_str(x + 47, at, att, 4);
	}
}

static void render_file_row(int row_in_win)
{
	int frows = file_window_rows();
	int fcols = file_window_cols();
	int col_w = fcols == 3 ? 18 : (fcols == 2 ? 27 : 54);
	int active = (g_mode != MODE_DIR);
	int c;

	if (g_view_count == 0)
	{
		if (row_in_win == 0) scr_row_str(LEFT_COL + 2, "No Files!", g_att_dim, LEFT_W - 2);
		return;
	}

	for (c = 0; c < fcols; c = c + 1)
	{
		int idx = g_file_top + c * frows + row_in_win;
		if (idx < g_view_count) render_file_entry(LEFT_COL + 1 + c * col_w, col_w, idx, active);
	}
}

/* ---- top path bar ---- */

static void draw_top_bar(void)
{
	char path[MAX_PATH];
	const char* badge = "";
	const char* sk = "Name";
	char right[28];
	int fi;

	scr_row_clear(g_att_text);
	if ((g_mode == MODE_BRANCH || g_mode == MODE_SHOWALL || g_mode == MODE_TAGGED) && (fi = cur_file_index()) >= 0)
	{
		dir_full_path(g_files[fi].dir, path, MAX_PATH);
	}
	else
	{
		dir_full_path(cur_dir_index(), path, MAX_PATH);
	}

	scr_row_str(1, "Path:", g_att_hdr, 5);
	scr_row_str(7, path, g_att_bright, 48);

	if (g_mode == MODE_BRANCH) badge = "BRANCH";
	else if (g_mode == MODE_SHOWALL) badge = "SHOWALL";
	else if (g_mode == MODE_TAGGED) badge = "TAGGED";
	else if (g_mode == MODE_FILE_EXPANDED) badge = "EXPAND";
	else if (g_mode == MODE_FILE_NORMAL) badge = "FILE";
	else badge = "DIR";

	if (g_sort_by == SORT_EXT) sk = "Ext";
	else if (g_sort_by == SORT_DATE) sk = "Date";
	else if (g_sort_by == SORT_SIZE) sk = "Size";

	right[0] = '[';
	x_strcpy(right + 1, badge);
	x_strcat(right, ":");
	x_strcat(right, sk);
	if (g_sort_rev) x_strcat(right, "-");
	x_strcat(right, "]");
	scr_row_str(SCR_COLS - x_strlen(right) - 1, right, g_att_dim, 24);
	scr_row_flush(0);
}

/* ---- highlighted command bar (rows 21-22) ---- */

static void draw_hotkey_line(int y, const char* label, const char* spec)
{
	int x = 11;
	int i = 0;

	scr_row_clear(g_att_text);
	scr_row_str(1, label, g_att_hdr, 9);
	while (spec[i] != 0 && x < SCR_COLS - 1)
	{
		if (spec[i] == '&' && spec[i + 1] != 0)
		{
			scr_row_put(x, (unsigned char)spec[i + 1], g_att_key);
			x = x + 1;
			i = i + 2;
		}
		else if (spec[i] == '^')
		{
			scr_row_put(x, '^', g_att_tag);
			x = x + 1;
			i = i + 1;
		}
		else
		{
			scr_row_put(x, (unsigned char)spec[i], g_att_text);
			x = x + 1;
			i = i + 1;
		}
	}
	scr_row_flush(y);
}

void draw_menu_bar(void)
{
	int alt = g_alt_sticky || g_menu_shift == 2;
	int ctrl = !alt && g_menu_shift == 1;

	if (g_mode == MODE_DIR)
	{
		if (alt)
		{
			draw_hotkey_line(21, "ALT DIR", "&File-disp  &Info  &Quit-dir  &Sort  &Tag-attr  &Untag-attr");
			draw_hotkey_line(22, "COMMANDS", "Press letter, or ESC / TAB to return to DIR menu");
		}
		else if (ctrl)
		{
			draw_hotkey_line(21, "CTRL DIR", "^&Showall-tagged  ^&Tag-all  ^&Untag-all");
			draw_hotkey_line(22, "COMMANDS", "Release CTRL for normal DIR commands");
		}
		else
		{
			draw_hotkey_line(21, "DIR", "&Avail  &Branch  &Delete  &Filespec  &Log  &Makedir  &Rename");
			draw_hotkey_line(22, "COMMANDS", "^&Showall  ^&Tag  ^&Untag  e&Xecute   (TAB/ALT: more)");
		}
	}
	else
	{
		if (alt)
		{
			draw_hotkey_line(21, "ALT FILE", "&Copy-tree  &File-disp  &Info  &Quit-dir  &Sort  &Tag-attr  &Untag-attr");
			draw_hotkey_line(22, "COMMANDS", "Press letter, or ESC / TAB to return to FILE menu");
		}
		else if (ctrl)
		{
			draw_hotkey_line(21, "CTRL FILE", "^&Attrib  ^&Copy  ^&Delete  ^&Invert  ^&Move  ^&Rename");
			draw_hotkey_line(22, "COMMANDS", "^&Tag-all  ^&Untag-all   (acts on tagged files)");
		}
		else
		{
			draw_hotkey_line(21, "FILE", "^&Attrib  ^&Copy  ^&Delete  &Filespec  &Log  ^&Move  ^&Rename");
			draw_hotkey_line(22, "COMMANDS", "^&Tag  ^&Untag  &View  e&Xecute  ^&Invert   (TAB/ALT: more)");
		}
	}
}

void draw_prompt_idle(void)
{
	scr_row_clear(g_att_text);
	if (g_dirs_truncated || g_files_truncated)
	{
		scr_row_str(1, "Note: disk exceeds table limit; showing first logged entries.", g_att_prompt, SCR_COLS - 2);
	}
	else if (g_mode == MODE_DIR)
	{
		scr_row_str(1, "Arrows scroll   ENTER file window   S showall   B branch   TAB alt-menu", g_att_dim,
		            SCR_COLS - 2);
	}
	else
	{
		scr_row_str(1, "Arrows scroll   SPACE tag   V view   ENTER expand/dir   ESC dir window", g_att_dim,
		            SCR_COLS - 2);
	}
	scr_row_flush(23);

	scr_row_clear(g_att_text);
	scr_row_str(1, "F1 Quit   F2 Help   F3 Cancel   TAB Alt-menu   Q Quit", g_att_frame, SCR_COLS - 2);
	scr_row_flush(24);
}

void draw_status_msg(const char* msg, int is_error)
{
	scr_row_clear(is_error ? g_att_err : g_att_text);
	scr_row_str(1, msg, is_error ? g_att_err : g_att_prompt, SCR_COLS - 2);
	scr_row_flush(23);
}

void ui_pause_error(const char* msg)
{
	char line[SCR_COLS];
	x_strncpy(line, msg, SCR_COLS - 22);
	x_strcat(line, " - press any key");
	draw_status_msg(line, 1);
	kb_read();
}

/* ---- full screen redraw ---- */

void draw_all(void)
{
	int trows = tree_window_rows();
	int frows = file_window_rows();
	int fcols = file_window_cols();
	int div_rel = is_split_mode() ? trows : -1;
	int rel;

	clamp_cursors();
	draw_top_bar();

	/* Top border (row 1) */
	scr_row_clear(g_att_frame);
	scr_row_put(0, CH_TL, g_att_frame);
	scr_row_fill(LEFT_COL, LEFT_W, CH_H, g_att_frame);
	scr_row_put(DIV_COL, CH_TT, g_att_frame);
	scr_row_fill(RIGHT_COL, RIGHT_W, CH_H, g_att_frame);
	scr_row_put(SCR_COLS - 1, CH_TR, g_att_frame);
	scr_row_flush(1);

	/* Body rows (2..19) */
	for (rel = 0; rel < BODY_ROWS; rel = rel + 1)
	{
		unsigned char ljoin = CH_V;
		unsigned char rjoin = CH_V;
		scr_row_clear(g_att_text);
		scr_row_put(0, CH_V, g_att_frame);
		render_right_cell(rel, &ljoin, &rjoin);

		if (rel == div_rel)
		{
			scr_row_put(0, CH_LT, g_att_frame);
			scr_row_fill(LEFT_COL, LEFT_W, CH_H, g_att_frame);
			ljoin = (ljoin == CH_LT) ? CH_CR : CH_RT;
		}
		else if (is_split_mode() && rel < trows)
		{
			render_tree_row(g_dir_top + rel);
			if (rel == 0 && g_dir_top > 0) ljoin = CH_UP;
			else if (rel == trows - 1 && g_dir_top + trows < g_dir_count) ljoin = CH_DN;
		}
		else
		{
			int frel = is_split_mode() ? (rel - trows - 1) : rel;
			render_file_row(frel);
			if (frel == 0 && g_file_top > 0) ljoin = CH_UP;
			else if (frel == frows - 1 && g_file_top + frows * fcols < g_view_count) ljoin = CH_DN;
		}

		scr_row_put(DIV_COL, ljoin, g_att_frame);
		scr_row_put(SCR_COLS - 1, rjoin, g_att_frame);
		scr_row_flush(BODY_TOP + rel);
	}

	/* Bottom border (row 20) */
	scr_row_clear(g_att_frame);
	scr_row_put(0, CH_BL, g_att_frame);
	scr_row_fill(LEFT_COL, LEFT_W, CH_H, g_att_frame);
	scr_row_put(DIV_COL, CH_BT, g_att_frame);
	scr_row_fill(RIGHT_COL, RIGHT_W, CH_H, g_att_frame);
	scr_row_put(SCR_COLS - 1, CH_BR, g_att_frame);
	scr_row_flush(20);

	draw_menu_bar();
	draw_prompt_idle();
}

/* ---- interactive prompt helpers (row 23) ---- */

int ui_prompt_line(const char* prompt, char* buf, int max_len)
{
	int plen = x_strlen(prompt);
	int len = x_strlen(buf);
	int first_key = (len > 0);
	int start_x = plen + 2;
	int avail = SCR_COLS - start_x - 2;
	int key;
	int ch;
	int sc;

	if (avail < 4) avail = 4;
	if (max_len > avail) max_len = avail;

	scr_cursor_show();
	for (;;)
	{
		scr_row_clear(g_att_text);
		scr_row_str(1, prompt, g_att_prompt, plen);
		scr_row_fill(start_x, max_len, ' ', g_att_sel);
		scr_row_str(start_x, buf, g_att_sel, max_len);
		scr_row_flush(23);
		scr_cursor_pos(start_x + (len < max_len ? len : max_len - 1), 23);

		key = kb_read();
		ch = key & 0xff;
		sc = (key >> 8) & 0xff;

		if (ch == 27 || sc == SCAN_F3)
		{
			scr_cursor_hide();
			return 0;
		}
		if (ch == 13)
		{
			scr_cursor_hide();
			return 1;
		}
		if (ch == 0 && sc == SCAN_RIGHT)
		{
			first_key = 0;
			continue;
		}
		if (ch == 8)
		{
			first_key = 0;
			if (len > 0)
			{
				len = len - 1;
				buf[len] = 0;
			}
		}
		else if (ch >= 32 && ch < 127)
		{
			if (first_key)
			{
				len = 0;
				buf[0] = 0;
				first_key = 0;
			}
			if (len < max_len)
			{
				buf[len] = (char)ch;
				len = len + 1;
				buf[len] = 0;
			}
		}
	}
}

int ui_prompt_yn(const char* prompt)
{
	int key;
	int ch;
	int sc;
	draw_status_msg(prompt, 0);
	for (;;)
	{
		key = kb_read();
		ch = x_upper((char)(key & 0xff));
		sc = (key >> 8) & 0xff;
		if (ch == 'Y') return 1;
		if (ch == 'N' || ch == 27 || sc == SCAN_F3) return 0;
	}
}

int ui_prompt_key(const char* prompt)
{
	int key;
	int ch;
	int sc;
	draw_status_msg(prompt, 0);
	key = kb_read();
	ch = key & 0xff;
	sc = (key >> 8) & 0xff;
	if (ch == 27 || sc == SCAN_F3) return 0;
	return (int)(unsigned char)x_upper((char)ch);
}

/* ---- built-in help & info overlays ---- */

static const char* const help_lines[] = {"XTREE for 8088 DOS - Quick Reference",
                                         "",
                                         "WINDOWS & NAVIGATION",
                                         "  Arrows, PgUp/PgDn, Home/End  Move highlight bar in active window",
                                         "  ENTER                        Dir -> File -> Expanded File -> Dir",
                                         "  ESC / F3                     Cancel prompt or return to Dir window",
                                         "  TAB / hold ALT               Show ALT commands (works in dui & DOS)",
                                         "  SPACE                        Toggle tag on highlighted file",
                                         "  F1 / Q                       Quit XTree (ALT+Q / ALT+F1: keep dir)",
                                         "",
                                         "DIRECTORY WINDOW COMMANDS",
                                         "  A  Available space on drive    B  Branch (files in dir + subdirs)",
                                         "  D  Delete empty directory      F  Filespec wildcard filter (*.*)",
                                         "  L  Log / re-scan disk drive    M  Make new subdirectory",
                                         "  R  Rename current directory    S  Showall (^S: tagged files only)",
                                         "  T  Tag dir files (^T: disk)    U  Untag dir files (^U: disk)",
                                         "  X  eXecute program or DOS cmd",
                                         "",
                                         "FILE WINDOW COMMANDS (^ = hold CTRL to act on all tagged files)",
                                         "  A / ^A  View or set attributes (+/- R A H S)",
                                         "  C / ^C  Copy file(s)           ALT+C  Copy tagged keeping dir tree",
                                         "  D / ^D  Delete file(s)         M / ^M Move file(s) to directory",
                                         "  R / ^R  Rename (wildcards ok)  V      View file (Text & Hex dump)",
                                         "  T / ^T  Tag file / all         U / ^U Untag file / all  (^I invert)",
                                         "  F  Filespec   L  Log disk      X  eXecute highlighted or command",
                                         "",
                                         "ALT COMMANDS (hold ALT+key or press TAB then key)",
                                         "  F  Cycle 3-col / 2-col / 1-col file display",
                                         "  S  Sort files by Name, Extension, Date, Size, or reverse Order",
                                         "  T / U  Tag / Untag files matching attributes (+A-R+H-S)",
                                         "  I  System, video adapter and memory info",
                                         "  Q  Quit leaving DOS in the highlighted directory",
                                         "",
                                         "FILE VIEWER (V)",
                                         "  Arrows, PgUp/PgDn, Home/End  Scroll   H  Toggle Text / Hex dump",
                                         "  /  Search text   N  Next match        ESC / ENTER  Return"};

#define HELP_COUNT ((int)(sizeof(help_lines) / sizeof(help_lines[0])))

void ui_show_help(void)
{
	int top = 0;
	int visible = 21;
	int key;
	int ch;
	int sc;
	int i;

	for (;;)
	{
		scr_row_clear(g_att_hdr);
		scr_row_str(1, "XTREE HELP", g_att_bright, 20);
		scr_row_str(50, "Arrows/PgUp/PgDn  ESC return", g_att_dim, 29);
		scr_row_flush(0);

		scr_row_clear(g_att_frame);
		scr_row_put(0, CH_TL, g_att_frame);
		scr_row_fill(1, SCR_COLS - 2, CH_H, g_att_frame);
		scr_row_put(SCR_COLS - 1, CH_TR, g_att_frame);
		scr_row_flush(1);

		for (i = 0; i < visible; i = i + 1)
		{
			int idx = top + i;
			scr_row_clear(g_att_text);
			scr_row_put(0, CH_V, g_att_frame);
			if (idx < HELP_COUNT)
			{
				const char* line = help_lines[idx];
				unsigned char att = (line[0] != ' ' && line[0] != 0) ? g_att_hdr : g_att_text;
				scr_row_str(2, line, att, SCR_COLS - 4);
			}
			scr_row_put(SCR_COLS - 1, CH_V, g_att_frame);
			scr_row_flush(2 + i);
		}

		scr_row_clear(g_att_frame);
		scr_row_put(0, CH_BL, g_att_frame);
		scr_row_fill(1, SCR_COLS - 2, CH_H, g_att_frame);
		scr_row_put(SCR_COLS - 1, CH_BR, g_att_frame);
		scr_row_flush(23);

		scr_row_clear(g_att_text);
		scr_row_str(1, "Press ESC, ENTER or F3 to return to XTree", g_att_prompt, SCR_COLS - 2);
		scr_row_flush(24);

		key = kb_read();
		ch = key & 0xff;
		sc = (key >> 8) & 0xff;
		if (ch == 27 || ch == 13 || sc == SCAN_F3 || sc == SCAN_F2) break;
		if (sc == SCAN_DOWN && top + visible < HELP_COUNT) top = top + 1;
		else if (sc == SCAN_UP && top > 0) top = top - 1;
		else if (sc == SCAN_PGDN)
		{
			top = top + visible - 2;
			if (top + visible > HELP_COUNT) top = HELP_COUNT - visible;
			if (top < 0) top = 0;
		}
		else if (sc == SCAN_PGUP)
		{
			top = top - (visible - 2);
			if (top < 0) top = 0;
		}
		else if (sc == SCAN_HOME) top = 0;
		else if (sc == SCAN_END)
		{
			top = HELP_COUNT - visible;
			if (top < 0) top = 0;
		}
	}
	draw_all();
}

void ui_show_info(void)
{
	char line[SCR_COLS];
	char n1[16];
	char n2[16];
	const char* vid = g_video_kind == VIDEO_MDA
	                      ? "MDA (B000h)"
	                      : (g_video_kind == VIDEO_CGA ? "CGA (B800h snow-safe)" : "EGA/VGA (B800h)");
	unsigned int free_kb = dos_free_mem_kb();

	fmt_u32_commas((unsigned long)g_dir_count, n1);
	fmt_u32_commas((unsigned long)g_file_count, n2);
	x_strcpy(line, "Dirs: ");
	x_strcat(line, n1);
	x_strcat(line, "/256  Files: ");
	x_strcat(line, n2);
	x_strcat(line, "/1400  Free RAM: ");
	fmt_u32_commas((unsigned long)free_kb, n1);
	x_strcat(line, n1);
	x_strcat(line, "K  Video: ");
	x_strcat(line, vid);
	draw_status_msg(line, 0);
	kb_read();
	draw_prompt_idle();
}
