/* xtree clone by Zac Walker. 1991 C programing assignment at QUT
 *
 * XTree for 8088 DOS - main entry point, global state, argument parsing and
 * keyboard event loop.
 */

#include "xtree.h"

/* ---- global storage (mostly BSS so the .EXE file stays compact) ---- */

struct DosDta g_dta;
struct DirEntry g_dirs[MAX_DIRS];
struct FileEntry g_files[MAX_FILES];
short g_tree_order[MAX_DIRS];
short g_view_files[MAX_FILES];
unsigned char g_io_buf[IO_BUFSIZE];
unsigned short g_saved_scr[SCR_COLS * SCR_ROWS];

int g_dir_count;
int g_file_count;
int g_view_count;
int g_dirs_truncated;
int g_files_truncated;

int g_drive;
int g_orig_drive;
char g_orig_cwd[MAX_PATH];
char g_vol_label[12];
unsigned long g_disk_free;

char g_filespec[16];
int g_mode;
int g_disp_fmt;
int g_sort_by;
int g_sort_rev;
int g_alt_sticky;
int g_menu_shift;

int g_dir_cur;
int g_dir_top;
int g_file_cur;
int g_file_top;

struct Stats g_disk_stats;
struct Stats g_dir_stats;

unsigned int g_vram_seg;
int g_video_kind;
int g_is_mono;
int g_cga_snow;
unsigned short g_orig_cursor;
unsigned char g_orig_cur_x;
unsigned char g_orig_cur_y;
unsigned char g_orig_mode;

unsigned char g_att_frame;
unsigned char g_att_text;
unsigned char g_att_bright;
unsigned char g_att_dim;
unsigned char g_att_sel;
unsigned char g_att_sel_tag;
unsigned char g_att_tag;
unsigned char g_att_key;
unsigned char g_att_hdr;
unsigned char g_att_err;
unsigned char g_att_prompt;

static int g_running = 1;
static int g_keep_dir_on_exit = 0;

/* ---- idle key waiter with live Ctrl/Alt command bar updates ---- */

static int wait_key_with_menu(void)
{
	int key = 0;
	for (;;)
	{
		int flags;
		int shift;
		if (kb_poll(&key)) return kb_read();
		flags = kb_shift_flags();
		shift = (flags & 0x08) ? 2 : ((flags & 0x04) ? 1 : 0);
		if (shift != g_menu_shift)
		{
			g_menu_shift = shift;
			draw_menu_bar();
		}
	}
}

/* ---- Alt command dispatcher (shared by Alt+key and TAB->key) ---- */

static void handle_alt_command(char letter)
{
	g_alt_sticky = 0;
	letter = x_upper(letter);
	if (letter == 'F')
	{
		g_disp_fmt = (g_disp_fmt + 1) % 3;
		clamp_cursors();
	}
	else if (letter == 'S')
	{
		op_sort_files();
	}
	else if (letter == 'T')
	{
		op_attr_tag(1, g_mode == MODE_DIR);
	}
	else if (letter == 'U')
	{
		op_attr_tag(0, g_mode == MODE_DIR);
	}
	else if (letter == 'C' && g_mode != MODE_DIR)
	{
		op_copy_files(1, 1);
	}
	else if (letter == 'I')
	{
		ui_show_info();
	}
	else if (letter == 'Q')
	{
		if (ui_prompt_yn("Quit XTree to current directory? (Y/N)"))
		{
			g_keep_dir_on_exit = 1;
			g_running = 0;
		}
	}
}

/* ---- Directory Window input ---- */

static void handle_dir_key(int ch, int sc)
{
	int trows = tree_window_rows();
	int prev_dir = g_dir_cur;
	char up;

	/* Alt+letter scan codes */
	if (ch == 0)
	{
		if (sc == SCAN_ALT_F1 || sc == SCAN_ALT_Q)
		{
			handle_alt_command('Q');
			return;
		}
		if (sc == SCAN_ALT_F)
		{
			handle_alt_command('F');
			return;
		}
		if (sc == SCAN_ALT_S)
		{
			handle_alt_command('S');
			return;
		}
		if (sc == SCAN_ALT_T)
		{
			handle_alt_command('T');
			return;
		}
		if (sc == SCAN_ALT_U)
		{
			handle_alt_command('U');
			return;
		}
		if (sc == SCAN_ALT_I)
		{
			handle_alt_command('I');
			return;
		}

		if (sc == SCAN_UP && g_dir_cur > 0) g_dir_cur = g_dir_cur - 1;
		else if (sc == SCAN_DOWN && g_dir_cur + 1 < g_dir_count) g_dir_cur = g_dir_cur + 1;
		else if (sc == SCAN_PGUP)
		{
			g_dir_cur = g_dir_cur - (trows > 1 ? trows - 1 : 1);
			if (g_dir_cur < 0) g_dir_cur = 0;
		}
		else if (sc == SCAN_PGDN)
		{
			g_dir_cur = g_dir_cur + (trows > 1 ? trows - 1 : 1);
			if (g_dir_cur >= g_dir_count) g_dir_cur = g_dir_count - 1;
		}
		else if (sc == SCAN_HOME) g_dir_cur = 0;
		else if (sc == SCAN_END) g_dir_cur = g_dir_count - 1;
		else if (sc == SCAN_LEFT)
		{
			int p = g_dirs[cur_dir_index()].parent;
			if (p >= 0) g_dir_cur = g_dirs[p].tree_pos;
		}
		else if (sc == SCAN_RIGHT)
		{
			int fc = g_dirs[cur_dir_index()].first_child;
			if (fc >= 0) g_dir_cur = g_dirs[fc].tree_pos;
		}
		else if (sc == SCAN_F1)
		{
			if (ui_prompt_yn("Quit XTree? (Y/N)")) g_running = 0;
		}
		else if (sc == SCAN_F2) ui_show_help();

		if (g_dir_cur != prev_dir)
		{
			g_file_cur = 0;
			g_file_top = 0;
			recompute_stats();
			rebuild_view_list();
		}
		return;
	}

	if (ch == 9)
	{
		g_alt_sticky = !g_alt_sticky;
		return;
	}
	if (g_alt_sticky)
	{
		if (ch == 27) g_alt_sticky = 0;
		else handle_alt_command((char)ch);
		return;
	}

	if (ch == 13)
	{
		if (g_view_count > 0)
		{
			g_mode = MODE_FILE_NORMAL;
			g_file_cur = 0;
			g_file_top = 0;
		}
		else
		{
			ui_pause_error("No matching files in directory");
		}
		return;
	}

	/* Ctrl commands (ASCII 1..26) */
	if (ch == 19) /* Ctrl+S: Showall tagged */
	{
		g_mode = MODE_TAGGED;
		g_file_cur = 0;
		g_file_top = 0;
		rebuild_view_list();
		if (g_view_count == 0)
		{
			g_mode = MODE_DIR;
			rebuild_view_list();
			ui_pause_error("No tagged files on disk");
		}
		return;
	}
	if (ch == 20) /* Ctrl+T: Tag all on disk */
	{
		tag_scope(1, 1);
		return;
	}
	if (ch == 21) /* Ctrl+U: Untag all on disk */
	{
		tag_scope(0, 1);
		return;
	}

	up = x_upper((char)ch);
	if (up == 'A') op_available();
	else if (up == 'B')
	{
		g_mode = MODE_BRANCH;
		g_file_cur = 0;
		g_file_top = 0;
		rebuild_view_list();
		if (g_view_count == 0)
		{
			g_mode = MODE_DIR;
			rebuild_view_list();
			ui_pause_error("No matching files in branch");
		}
	}
	else if (up == 'D') op_deletedir();
	else if (up == 'F') op_filespec();
	else if (up == 'L') op_log_disk();
	else if (up == 'M') op_makedir();
	else if (up == 'R') op_renamedir();
	else if (up == 'S')
	{
		g_mode = MODE_SHOWALL;
		g_file_cur = 0;
		g_file_top = 0;
		rebuild_view_list();
		if (g_view_count == 0)
		{
			g_mode = MODE_DIR;
			rebuild_view_list();
			ui_pause_error("No matching files on disk");
		}
	}
	else if (up == 'T') tag_scope(1, 0);
	else if (up == 'U') tag_scope(0, 0);
	else if (up == 'X') op_execute();
	else if (up == 'Q')
	{
		if (ui_prompt_yn("Quit XTree? (Y/N)")) g_running = 0;
	}
	else if (ch == '?') ui_show_help();
}

/* ---- File Window input (Normal, Expanded, Branch, Showall, Tagged) ---- */

static void return_to_dir_window(void)
{
	int fi = cur_file_index();
	if ((g_mode == MODE_BRANCH || g_mode == MODE_SHOWALL || g_mode == MODE_TAGGED) && fi >= 0)
	{
		g_dir_cur = g_dirs[g_files[fi].dir].tree_pos;
	}
	g_mode = MODE_DIR;
	g_file_cur = 0;
	g_file_top = 0;
	recompute_stats();
	rebuild_view_list();
	clamp_cursors();
}

static void handle_file_key(int ch, int sc)
{
	int frows = file_window_rows();
	int fcols = file_window_cols();
	int page = frows * fcols;
	int fi;
	char up;

	if (ch == 0)
	{
		if (sc == SCAN_ALT_F1 || sc == SCAN_ALT_Q)
		{
			handle_alt_command('Q');
			return;
		}
		if (sc == SCAN_ALT_C)
		{
			handle_alt_command('C');
			return;
		}
		if (sc == SCAN_ALT_F)
		{
			handle_alt_command('F');
			return;
		}
		if (sc == SCAN_ALT_S)
		{
			handle_alt_command('S');
			return;
		}
		if (sc == SCAN_ALT_T)
		{
			handle_alt_command('T');
			return;
		}
		if (sc == SCAN_ALT_U)
		{
			handle_alt_command('U');
			return;
		}
		if (sc == SCAN_ALT_I)
		{
			handle_alt_command('I');
			return;
		}

		if (sc == SCAN_F3)
		{
			return_to_dir_window();
			return;
		}
		if (sc == SCAN_F1)
		{
			if (ui_prompt_yn("Quit XTree? (Y/N)")) g_running = 0;
			return;
		}
		if (sc == SCAN_F2)
		{
			ui_show_help();
			return;
		}

		if (g_view_count <= 0) return;

		if (sc == SCAN_UP && g_file_cur > 0) g_file_cur = g_file_cur - 1;
		else if (sc == SCAN_DOWN && g_file_cur + 1 < g_view_count) g_file_cur = g_file_cur + 1;
		else if (sc == SCAN_LEFT)
		{
			g_file_cur = g_file_cur - frows;
			if (g_file_cur < 0) g_file_cur = 0;
		}
		else if (sc == SCAN_RIGHT)
		{
			g_file_cur = g_file_cur + frows;
			if (g_file_cur >= g_view_count) g_file_cur = g_view_count - 1;
		}
		else if (sc == SCAN_PGUP)
		{
			g_file_cur = g_file_cur - (page > 1 ? page : 1);
			if (g_file_cur < 0) g_file_cur = 0;
		}
		else if (sc == SCAN_PGDN)
		{
			g_file_cur = g_file_cur + (page > 1 ? page : 1);
			if (g_file_cur >= g_view_count) g_file_cur = g_view_count - 1;
		}
		else if (sc == SCAN_HOME) g_file_cur = 0;
		else if (sc == SCAN_END) g_file_cur = g_view_count - 1;
		else if (sc == SCAN_DEL) op_delete_files(0);
		return;
	}

	if (ch == 9)
	{
		g_alt_sticky = !g_alt_sticky;
		return;
	}
	if (g_alt_sticky)
	{
		if (ch == 27) g_alt_sticky = 0;
		else handle_alt_command((char)ch);
		return;
	}

	if (ch == 27)
	{
		return_to_dir_window();
		return;
	}
	if (ch == 13)
	{
		if (g_mode == MODE_FILE_NORMAL) g_mode = MODE_FILE_EXPANDED;
		else return_to_dir_window();
		return;
	}
	if (ch == ' ')
	{
		fi = cur_file_index();
		if (fi >= 0)
		{
			g_files[fi].flags = (unsigned char)(g_files[fi].flags ^ FFLAG_TAG);
			recompute_stats();
			if (g_file_cur + 1 < g_view_count) g_file_cur = g_file_cur + 1;
		}
		return;
	}

	/* Ctrl commands on tagged files */
	if (ch == 1) op_attr_files(1);         /* Ctrl+A */
	else if (ch == 3) op_copy_files(1, 0); /* Ctrl+C */
	else if (ch == 4) op_delete_files(1);  /* Ctrl+D */
	else if (ch == 14) invert_tags_view(); /* Ctrl+N fallback */
	else if (ch == 18) op_rename_files(1); /* Ctrl+R */
	else if (ch == 20)
	{
		tag_scope(1, 0); /* Ctrl+T */
		if (g_mode == MODE_TAGGED) rebuild_view_list();
	}
	else if (ch == 21)
	{
		tag_scope(0, 0); /* Ctrl+U */
		if (g_mode == MODE_TAGGED) rebuild_view_list();
	}
	else if (ch == 23) op_move_files(1); /* Ctrl+W fallback for Move if Ctrl+M == Enter */
	else
	{
		up = x_upper((char)ch);
		if (up == 'A') op_attr_files(0);
		else if (up == 'C') op_copy_files(0, 0);
		else if (up == 'D') op_delete_files(0);
		else if (up == 'F') op_filespec();
		else if (up == 'I') invert_tags_view();
		else if (up == 'L')
		{
			op_log_disk();
			return;
		}
		else if (up == 'M') op_move_files(0);
		else if (up == 'R') op_rename_files(0);
		else if (up == 'T')
		{
			fi = cur_file_index();
			if (fi >= 0)
			{
				g_files[fi].flags = (unsigned char)(g_files[fi].flags | FFLAG_TAG);
				recompute_stats();
				if (g_file_cur + 1 < g_view_count) g_file_cur = g_file_cur + 1;
			}
		}
		else if (up == 'U')
		{
			fi = cur_file_index();
			if (fi >= 0)
			{
				g_files[fi].flags = (unsigned char)(g_files[fi].flags & ~FFLAG_TAG);
				recompute_stats();
				if (g_file_cur + 1 < g_view_count) g_file_cur = g_file_cur + 1;
			}
		}
		else if (up == 'V') op_view_file();
		else if (up == 'X') op_execute();
		else if (up == 'Q')
		{
			if (ui_prompt_yn("Quit XTree? (Y/N)")) g_running = 0;
		}
		else if (ch == '?') ui_show_help();
	}

	if (g_view_count == 0 && g_mode != MODE_DIR)
	{
		return_to_dir_window();
	}
}

/* ---- entry point ---- */

int main(void)
{
	char cmdline[80];
	char start_path[MAX_PATH];
	int start_drive;
	int i;

	dos_set_dta(&g_dta);
	g_orig_drive = dos_get_drive();
	g_orig_cwd[0] = '\\';
	dos_getcwd(0, g_orig_cwd + 1);

	start_drive = g_orig_drive;
	x_strcpy(start_path, g_orig_cwd);

	dos_read_cmdline(cmdline, sizeof(cmdline));
	i = 0;
	while (cmdline[i] == ' ' || cmdline[i] == '\t') i = i + 1;
	if (cmdline[i] != 0)
	{
		if (cmdline[i + 1] == ':' && x_upper(cmdline[i]) >= 'A' && x_upper(cmdline[i]) <= 'Z')
		{
			start_drive = x_upper(cmdline[i]) - 'A';
			x_strncpy(start_path, cmdline + i + 2, MAX_PATH);
		}
		else
		{
			x_strncpy(start_path, cmdline + i, MAX_PATH);
		}
	}

	x_strcpy(g_filespec, "*.*");
	g_mode = MODE_DIR;
	g_disp_fmt = DISP_3COL;
	g_sort_by = SORT_NAME;
	g_sort_rev = 0;
	g_alt_sticky = 0;
	g_menu_shift = 0;

	video_init();
	draw_status_msg("XTree for 8088 DOS - Logging disk...", 0);

	if (!scan_drive(start_drive, start_path))
	{
		if (start_drive != g_orig_drive) scan_drive(g_orig_drive, g_orig_cwd);
	}

	while (g_running)
	{
		int key;
		int ch;
		int sc;

		draw_all();
		key = wait_key_with_menu();
		ch = key & 0xff;
		sc = (key >> 8) & 0xff;

		/* Ctrl+M arrives as ASCII 13 with scan 0x32 (vs Enter scan 0x1c)! */
		if (g_mode != MODE_DIR && ch == 13 && sc == 0x32)
		{
			op_move_files(1);
			if (g_view_count == 0 && g_mode != MODE_DIR) return_to_dir_window();
			continue;
		}
		/* Ctrl+I arrives as ASCII 9 with scan 0x17 (vs Tab scan 0x0f)! */
		if (g_mode != MODE_DIR && ch == 9 && sc == 0x17)
		{
			invert_tags_view();
			continue;
		}

		if (g_mode == MODE_DIR) handle_dir_key(ch, sc);
		else handle_file_key(ch, sc);
	}

	video_restore();
	if (g_keep_dir_on_exit)
	{
		char exit_path[MAX_PATH];
		int fi = cur_file_index();
		if (g_mode != MODE_DIR && fi >= 0) dir_full_path(g_files[fi].dir, exit_path, MAX_PATH);
		else dir_full_path(cur_dir_index(), exit_path, MAX_PATH);
		dos_set_drive(g_drive);
		dos_chdir(exit_path);
	}
	else
	{
		dos_set_drive(g_orig_drive);
		dos_chdir(g_orig_cwd);
	}
	return 0;
}
