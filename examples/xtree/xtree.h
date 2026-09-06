/* xtree clone by Zac Walker. 1991 C programing assignment at QUT
 *
 * XTree for 8088 DOS - a lightweight classic tree-and-file manager built with
 * ddc for real IBM PC 5150 hardware (8088, MDA/CGA/EGA/VGA, DOS 2.0+) and
 * libdos.
 */

#ifndef XTREE_H
#define XTREE_H

/* ---- limits (sized to fit small-model 64 KiB DS comfortably on a 5150) ---- */

#define MAX_DIRS 256
#define MAX_FILES 1400
#define MAX_PATH 80
#define MAX_DEPTH 14
#define IO_BUFSIZE 4096

/* ---- screen geometry (80x25 text mode) ---- */

#define SCR_COLS 80
#define SCR_ROWS 25
#define LEFT_COL 1
#define LEFT_W 56
#define DIV_COL 57
#define RIGHT_COL 58
#define RIGHT_W 21
#define BODY_TOP 2
#define BODY_BOT 19
#define BODY_ROWS 18

/* ---- DOS file attributes ---- */

#define ATTR_RO 0x01
#define ATTR_HID 0x02
#define ATTR_SYS 0x04
#define ATTR_VOL 0x08
#define ATTR_DIR 0x10
#define ATTR_ARC 0x20
#define ATTR_ALL 0x37

/* ---- internal flags ---- */

#define FFLAG_TAG 0x01
#define FFLAG_MATCH 0x02

/* ---- view modes ---- */

enum
{
	MODE_DIR = 0,
	MODE_FILE_NORMAL,
	MODE_FILE_EXPANDED,
	MODE_BRANCH,
	MODE_SHOWALL,
	MODE_TAGGED
};

/* ---- file list display formats ---- */

enum
{
	DISP_3COL = 0,
	DISP_2COL,
	DISP_1COL
};

/* ---- sort keys ---- */

enum
{
	SORT_NAME = 0,
	SORT_EXT,
	SORT_DATE,
	SORT_SIZE
};

/* ---- video adapter kinds ---- */

enum
{
	VIDEO_MDA = 0,
	VIDEO_CGA,
	VIDEO_EGAVGA
};

/* ---- key codes (BIOS INT 16h AH<<8 | AL) ---- */

#define KEY_ESC 0x011b
#define KEY_BS 0x0e08
#define KEY_TAB 0x0f09
#define KEY_ENTER 0x1c0d
#define KEY_SPACE 0x3920

#define SCAN_F1 0x3b
#define SCAN_F2 0x3c
#define SCAN_F3 0x3d
#define SCAN_HOME 0x47
#define SCAN_UP 0x48
#define SCAN_PGUP 0x49
#define SCAN_LEFT 0x4b
#define SCAN_RIGHT 0x4d
#define SCAN_END 0x4f
#define SCAN_DOWN 0x50
#define SCAN_PGDN 0x51
#define SCAN_DEL 0x53
#define SCAN_ALT_F1 0x68

#define SCAN_ALT_A 0x1e
#define SCAN_ALT_C 0x2e
#define SCAN_ALT_F 0x21
#define SCAN_ALT_I 0x17
#define SCAN_ALT_M 0x32
#define SCAN_ALT_Q 0x10
#define SCAN_ALT_S 0x1f
#define SCAN_ALT_T 0x14
#define SCAN_ALT_U 0x16
#define SCAN_ALT_X 0x2d

/* ---- DOS DTA structure (43 bytes, packed) ---- */

struct DosDta
{
	unsigned char reserved[21];
	unsigned char attr;
	unsigned short time;
	unsigned short date;
	unsigned long size;
	char name[13];
};

/* ---- directory & file records (packed by ddc DOS data model) ---- */

struct DirEntry
{
	char name[13];
	short parent;
	short first_child;
	short next_sibling;
	short tree_pos;
	short subtree_end;
	unsigned char depth;
};

struct FileEntry
{
	char name[13];
	short dir;
	unsigned long size;
	unsigned short date;
	unsigned short time;
	unsigned char attr;
	unsigned char flags;
};

struct Stats
{
	int total_files;
	unsigned long total_bytes;
	int match_files;
	unsigned long match_bytes;
	int tag_files;
	unsigned long tag_bytes;
};

/* ---- global application state ---- */

extern struct DosDta g_dta;
extern struct DirEntry g_dirs[MAX_DIRS];
extern struct FileEntry g_files[MAX_FILES];
extern short g_tree_order[MAX_DIRS];
extern short g_view_files[MAX_FILES];
extern unsigned char g_io_buf[IO_BUFSIZE];
extern unsigned short g_saved_scr[SCR_COLS * SCR_ROWS];

extern int g_dir_count;
extern int g_file_count;
extern int g_view_count;
extern int g_dirs_truncated;
extern int g_files_truncated;

extern int g_drive; /* 0='A', 2='C', ... */
extern int g_orig_drive;
extern char g_orig_cwd[MAX_PATH];
extern char g_vol_label[12];
extern unsigned long g_disk_free;

extern char g_filespec[16];
extern int g_mode;
extern int g_disp_fmt;
extern int g_sort_by;
extern int g_sort_rev;
extern int g_alt_sticky; /* toggled by TAB so Alt commands work everywhere */
extern int g_menu_shift; /* 0=normal, 1=ctrl, 2=alt */

extern int g_dir_cur;  /* index into g_tree_order[] */
extern int g_dir_top;  /* top visible index in g_tree_order[] */
extern int g_file_cur; /* index into g_view_files[] */
extern int g_file_top; /* top visible index in g_view_files[] */

extern struct Stats g_disk_stats;
extern struct Stats g_dir_stats;

extern unsigned int g_vram_seg;
extern int g_video_kind;
extern int g_is_mono;
extern int g_cga_snow;
extern unsigned short g_orig_cursor;
extern unsigned char g_orig_cur_x;
extern unsigned char g_orig_cur_y;
extern unsigned char g_orig_mode;

/* ---- palette (attribute bytes, set for color or mono) ---- */

extern unsigned char g_att_frame;
extern unsigned char g_att_text;
extern unsigned char g_att_bright;
extern unsigned char g_att_dim;
extern unsigned char g_att_sel;
extern unsigned char g_att_sel_tag;
extern unsigned char g_att_tag;
extern unsigned char g_att_key;
extern unsigned char g_att_hdr;
extern unsigned char g_att_err;
extern unsigned char g_att_prompt;

/* ---- dosio.c ---- */

int x_strlen(const char* s);
void x_strcpy(char* dst, const char* src);
void x_strncpy(char* dst, const char* src, int cap);
void x_strcat(char* dst, const char* src);
void x_strncat(char* dst, const char* src, int cap);
char x_upper(char c);
int x_stricmp(const char* a, const char* b);
int x_strcmp(const char* a, const char* b);
void x_memcpy(void* dst, const void* src, int n);
void x_memset(void* dst, int v, int n);
void x_strupper(char* s);

void fmt_u32_commas(unsigned long val, char* out);
void fmt_u32_right(unsigned long val, char* out, int width);
void fmt_date(unsigned short d, char* out);
void fmt_time(unsigned short t, char* out);
void fmt_attr(unsigned char a, char* out);
void fmt_name_83(const char* name, char* out);

void video_init(void);
void video_restore(void);
void video_save_to_buf(unsigned short* buf);
void video_load_from_buf(const unsigned short* buf);
void scr_cursor_hide(void);
void scr_cursor_show(void);
void scr_cursor_pos(int x, int y);
void scr_row_clear(unsigned char attr);
void scr_row_put(int x, unsigned char ch, unsigned char attr);
void scr_row_str(int x, const char* s, unsigned char attr, int max_w);
void scr_row_fill(int x, int count, unsigned char ch, unsigned char attr);
void scr_row_flush(int y);

int kb_shift_flags(void);
int kb_poll(int* key);
int kb_read(void);
int kb_check_cancel(void);

void dos_set_dta(struct DosDta* dta);
int dos_get_drive(void);
int dos_set_drive(int drive);
int dos_disk_free(int drive_1based, unsigned long* out_free);
int dos_getcwd(int drive_1based, char* out);
int dos_chdir(const char* path);
int dos_mkdir(const char* path);
int dos_rmdir(const char* path);
int dos_delete(const char* path);
int dos_rename(const char* old_path, const char* new_path);
int dos_get_attr(const char* path, unsigned char* out_attr);
int dos_set_attr(const char* path, unsigned char attr);
int dos_open(const char* path, int mode);
int dos_create(const char* path, unsigned char attr);
void dos_close(int handle);
int dos_read(int handle, void* buf, int len);
int dos_write(int handle, const void* buf, int len);
unsigned long dos_seek(int handle, unsigned long offset, int origin);
int dos_get_ftime(int handle, unsigned short* date, unsigned short* time);
int dos_set_ftime(int handle, unsigned short date, unsigned short time);
int dos_find_first(const char* pattern, int attr);
int dos_find_next(void);
void dos_get_volume_label(int drive, char* out);
int dos_exec(const char* path, const char* tail);
unsigned int dos_free_mem_kb(void);
void dos_read_cmdline(char* out, int cap);
void dos_get_comspec(char* out, int cap);

/* ---- tree.c ---- */

void dir_full_path(int dir_idx, char* out, int cap);
void file_full_path(int file_idx, char* out, int cap);
int match_filespec(const char* name, const char* spec);
void apply_filespec(void);
void recompute_stats(void);
void rebuild_tree_order(void);
void rebuild_view_list(void);
int scan_drive(int drive, const char* start_subdir);
int cur_dir_index(void);
int cur_file_index(void);
void tag_scope(int set_tag, int whole_disk);
void tag_by_attr(const char* expr, int set_tag, int whole_disk);
void invert_tags_view(void);
void remove_file_entry(int file_idx);
int find_dir_by_path(const char* path);

/* ---- screen.c ---- */

int tree_window_rows(void);
int file_window_rows(void);
int file_window_cols(void);
void clamp_cursors(void);
void draw_all(void);
void draw_menu_bar(void);
void draw_prompt_idle(void);
void draw_status_msg(const char* msg, int is_error);
void ui_pause_error(const char* msg);
int ui_prompt_line(const char* prompt, char* buf, int max_len);
int ui_prompt_yn(const char* prompt);
int ui_prompt_key(const char* prompt);
void ui_show_help(void);
void ui_show_info(void);

/* ---- ops.c ---- */

void op_view_file(void);
void op_copy_files(int tagged, int preserve_tree);
void op_move_files(int tagged);
void op_delete_files(int tagged);
void op_rename_files(int tagged);
void op_attr_files(int tagged);
void op_makedir(void);
void op_deletedir(void);
void op_renamedir(void);
void op_filespec(void);
void op_log_disk(void);
void op_available(void);
void op_sort_files(void);
void op_attr_tag(int set_tag, int whole_disk);
void op_execute(void);

#endif
