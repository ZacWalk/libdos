/* xtree clone by Zac Walker. 1991 C programing assignment at QUT
 *
 * Low-level DOS, BIOS, video, keyboard and formatting routines for XTree.
 * Uses only 8086 instructions, BIOS INT 10h AH=00h-0Fh (IBM 5150 safe),
 * BIOS INT 16h AH=00h-02h (83-key XT safe), and DOS 2.0+ INT 21h services.
 */

#include "xtree.h"

/* ---- string and memory helpers ---- */

int x_strlen(const char* s)
{
	int n = 0;
	while (s[n] != 0) n = n + 1;
	return n;
}

void x_strcpy(char* dst, const char* src)
{
	while (*src != 0)
	{
		*dst = *src;
		dst = dst + 1;
		src = src + 1;
	}
	*dst = 0;
}

void x_strncpy(char* dst, const char* src, int cap)
{
	int i = 0;
	if (cap <= 0) return;
	while (i < cap - 1 && src[i] != 0)
	{
		dst[i] = src[i];
		i = i + 1;
	}
	dst[i] = 0;
}

void x_strcat(char* dst, const char* src)
{
	while (*dst != 0) dst = dst + 1;
	x_strcpy(dst, src);
}

void x_strncat(char* dst, const char* src, int cap)
{
	int len = x_strlen(dst);
	if (cap <= len) return;
	x_strncpy(dst + len, src, cap - len);
}

char x_upper(char c)
{
	if (c >= 'a' && c <= 'z') return (char)(c - 32);
	return c;
}

void x_strupper(char* s)
{
	while (*s != 0)
	{
		*s = x_upper(*s);
		s = s + 1;
	}
}

int x_stricmp(const char* a, const char* b)
{
	while (*a != 0 && x_upper(*a) == x_upper(*b))
	{
		a = a + 1;
		b = b + 1;
	}
	return (int)(unsigned char)x_upper(*a) - (int)(unsigned char)x_upper(*b);
}

int x_strcmp(const char* a, const char* b)
{
	while (*a != 0 && *a == *b)
	{
		a = a + 1;
		b = b + 1;
	}
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

void x_memcpy(void* dst, const void* src, int n)
{
	unsigned char* d = (unsigned char*)dst;
	const unsigned char* s = (const unsigned char*)src;
	int i;
	for (i = 0; i < n; i = i + 1) d[i] = s[i];
}

void x_memset(void* dst, int v, int n)
{
	unsigned char* d = (unsigned char*)dst;
	int i;
	for (i = 0; i < n; i = i + 1) d[i] = (unsigned char)v;
}

/* ---- formatting helpers ---- */

void fmt_u32_commas(unsigned long val, char* out)
{
	char rev[16];
	int n = 0;
	int digits = 0;
	int i;

	if (val == 0)
	{
		out[0] = '0';
		out[1] = 0;
		return;
	}
	while (val != 0)
	{
		if (digits > 0 && (digits % 3) == 0)
		{
			rev[n] = ',';
			n = n + 1;
		}
		rev[n] = (char)('0' + (int)(val % 10));
		n = n + 1;
		digits = digits + 1;
		val = val / 10;
	}
	for (i = 0; i < n; i = i + 1) out[i] = rev[n - 1 - i];
	out[n] = 0;
}

void fmt_u32_right(unsigned long val, char* out, int width)
{
	char num[16];
	int len;
	int pad;
	int i;

	fmt_u32_commas(val, num);
	len = x_strlen(num);
	if (len >= width)
	{
		x_strncpy(out, num, width + 1);
		return;
	}
	pad = width - len;
	for (i = 0; i < pad; i = i + 1) out[i] = ' ';
	for (i = 0; i < len; i = i + 1) out[pad + i] = num[i];
	out[width] = 0;
}

/* DOS packed date -> "MM-DD-YY" (8 chars) */
void fmt_date(unsigned short d, char* out)
{
	int year = ((d >> 9) & 0x7f) + 80;
	int month = (d >> 5) & 0x0f;
	int day = d & 0x1f;
	year = year % 100;
	out[0] = (char)('0' + month / 10);
	out[1] = (char)('0' + month % 10);
	out[2] = '-';
	out[3] = (char)('0' + day / 10);
	out[4] = (char)('0' + day % 10);
	out[5] = '-';
	out[6] = (char)('0' + year / 10);
	out[7] = (char)('0' + year % 10);
	out[8] = 0;
}

/* DOS packed time -> "HH:MMa" / "HH:MMp" (6 chars) */
void fmt_time(unsigned short t, char* out)
{
	int hour = (t >> 11) & 0x1f;
	int minute = (t >> 5) & 0x3f;
	char ap = 'a';
	if (hour >= 12)
	{
		ap = 'p';
		if (hour > 12) hour = hour - 12;
	}
	if (hour == 0) hour = 12;
	out[0] = hour >= 10 ? (char)('0' + hour / 10) : ' ';
	out[1] = (char)('0' + hour % 10);
	out[2] = ':';
	out[3] = (char)('0' + minute / 10);
	out[4] = (char)('0' + minute % 10);
	out[5] = ap;
	out[6] = 0;
}

void fmt_attr(unsigned char a, char* out)
{
	out[0] = (a & ATTR_ARC) ? 'a' : '.';
	out[1] = (a & ATTR_RO) ? 'r' : '.';
	out[2] = (a & ATTR_HID) ? 'h' : '.';
	out[3] = (a & ATTR_SYS) ? 's' : '.';
	out[4] = 0;
}

/* Formats "FILE.EXT" into fixed 12-char "FILE    .EXT" or "FILE        ". */
void fmt_name_83(const char* name, char* out)
{
	int i = 0;
	int p = 0;
	int dot = -1;

	for (i = 0; name[i] != 0; i = i + 1)
	{
		if (name[i] == '.') dot = i;
	}
	for (i = 0; i < 12; i = i + 1) out[i] = ' ';
	out[12] = 0;

	if (dot < 0)
	{
		for (i = 0; name[i] != 0 && i < 8; i = i + 1) out[i] = name[i];
	}
	else
	{
		for (i = 0; i < dot && i < 8; i = i + 1) out[i] = name[i];
		out[8] = '.';
		p = dot + 1;
		for (i = 0; name[p + i] != 0 && i < 3; i = i + 1) out[9 + i] = name[p + i];
	}
}

/* ---- video & fast VRAM row output ---- */

static unsigned short vrow[SCR_COLS];
static int cga_retrace_count;

static void cga_wait_vblank(void)
{
	/* Synchronize every 2 rows during full redraw so 8088 stays snappy while
	 * keeping writes inside vertical retrace on an IBM 5150 CGA. */
	if ((cga_retrace_count & 1) == 0)
	{
		int guard = 0;
		while ((__inb(0x3da) & 0x08) != 0 && guard < 4000) guard = guard + 1;
		guard = 0;
		while ((__inb(0x3da) & 0x08) == 0 && guard < 12000) guard = guard + 1;
	}
	cga_retrace_count = cga_retrace_count + 1;
}

void video_save_to_buf(unsigned short* buf)
{
	__far_copy(__seg(), (unsigned int)buf, g_vram_seg, 0, SCR_COLS * SCR_ROWS * 2);
}

void video_load_from_buf(const unsigned short* buf)
{
	int y;
	for (y = 0; y < SCR_ROWS; y = y + 1)
	{
		if (g_cga_snow) cga_wait_vblank();
		__far_copy(g_vram_seg, (unsigned int)(y * SCR_COLS * 2), __seg(), (unsigned int)(buf + y * SCR_COLS),
		           SCR_COLS * 2);
	}
}

void video_init(void)
{
	int info;
	int mode;

	info = __int10(0x0f00, 0, 0, 0);
	mode = info & 0xff;
	g_orig_mode = (unsigned char)mode;

	__int10(0x0300, 0, 0, 0);
	g_orig_cursor = (unsigned short)__cx;
	g_orig_cur_x = (unsigned char)(__dx & 0xff);
	g_orig_cur_y = (unsigned char)((__dx >> 8) & 0xff);

	if (mode == 7)
	{
		g_vram_seg = 0xb000;
		g_video_kind = VIDEO_MDA;
		g_is_mono = 1;
		g_cga_snow = 0;
	}
	else
	{
		if (mode != 2 && mode != 3)
		{
			__int10(0x0003, 0, 0, 0);
			mode = 3;
		}
		g_vram_seg = 0xb800;
		g_is_mono = (mode == 2);
		/* Detect EGA/VGA via INT 10h AH=12h BL=10h (BL stays 10h on CGA). */
		__int10(0x1200, 0x0010, 0, 0);
		if ((__bx & 0xff) != 0x10)
		{
			g_video_kind = VIDEO_EGAVGA;
			g_cga_snow = 0;
		}
		else
		{
			g_video_kind = VIDEO_CGA;
			g_cga_snow = 1;
		}
	}

	if (g_is_mono)
	{
		g_att_frame = 0x07;
		g_att_text = 0x07;
		g_att_bright = 0x0f;
		g_att_dim = 0x07;
		g_att_sel = 0x70;
		g_att_sel_tag = 0x70;
		g_att_tag = 0x0f;
		g_att_key = 0x0f;
		g_att_hdr = 0x0f;
		g_att_err = 0x70;
		g_att_prompt = 0x0f;
	}
	else
	{
		/* Classic XTree color palette: cyan frame & chrome on black, bright
		 * white highlights, yellow tags, reverse cyan/white selection bar. */
		g_att_frame = 0x03;   /* cyan on black */
		g_att_text = 0x07;    /* light grey on black */
		g_att_bright = 0x0f;  /* bright white on black */
		g_att_dim = 0x0b;     /* light cyan on black */
		g_att_sel = 0x30;     /* black on cyan */
		g_att_sel_tag = 0x3e; /* yellow on cyan */
		g_att_tag = 0x0e;     /* yellow on black */
		g_att_key = 0x0f;     /* bright white hotkey */
		g_att_hdr = 0x0b;     /* light cyan header */
		g_att_err = 0x4f;     /* bright white on red */
		g_att_prompt = 0x0e;  /* yellow prompt */
	}

	video_save_to_buf(g_saved_scr);
	scr_cursor_hide();
}

void video_restore(void)
{
	video_load_from_buf(g_saved_scr);
	scr_cursor_pos(g_orig_cur_x, g_orig_cur_y);
	__int10(0x0100, 0, (int)g_orig_cursor, 0);
}

void scr_cursor_hide(void)
{
	__int10(0x0100, 0, 0x2000, 0);
}

void scr_cursor_show(void)
{
	__int10(0x0100, 0, (int)(g_orig_cursor & 0x1f1f), 0);
}

void scr_cursor_pos(int x, int y)
{
	__int10(0x0200, 0, 0, ((y & 0xff) << 8) | (x & 0xff));
}

void scr_row_clear(unsigned char attr)
{
	unsigned short cell = (unsigned short)(((unsigned short)attr << 8) | ' ');
	int x;
	for (x = 0; x < SCR_COLS; x = x + 1) vrow[x] = cell;
}

void scr_row_put(int x, unsigned char ch, unsigned char attr)
{
	if (x >= 0 && x < SCR_COLS) vrow[x] = (unsigned short)(((unsigned short)attr << 8) | ch);
}

void scr_row_str(int x, const char* s, unsigned char attr, int max_w)
{
	int i = 0;
	unsigned short hi = (unsigned short)((unsigned short)attr << 8);
	while (s[i] != 0 && i < max_w && x + i < SCR_COLS)
	{
		if (x + i >= 0) vrow[x + i] = (unsigned short)(hi | (unsigned char)s[i]);
		i = i + 1;
	}
}

void scr_row_fill(int x, int count, unsigned char ch, unsigned char attr)
{
	unsigned short cell = (unsigned short)(((unsigned short)attr << 8) | ch);
	int i;
	for (i = 0; i < count; i = i + 1)
	{
		if (x + i >= 0 && x + i < SCR_COLS) vrow[x + i] = cell;
	}
}

void scr_row_flush(int y)
{
	if (y < 0 || y >= SCR_ROWS) return;
	if (g_cga_snow) cga_wait_vblank();
	__far_copy(g_vram_seg, (unsigned int)(y * SCR_COLS * 2), __seg(), (unsigned int)vrow, SCR_COLS * 2);
}

/* ---- BIOS keyboard (INT 16h AH=00h/01h/02h, 5150 XT compatible) ---- */

int kb_shift_flags(void)
{
	return __int16(0x0200, 0, 0, 0) & 0xff;
}

int kb_poll(int* key)
{
	int k = __int16(0x0100, 0, 0, 0);
	if (__zf != 0) return 0;
	if (key != (int*)0) *key = k;
	return 1;
}

int kb_read(void)
{
	return __int16(0x0000, 0, 0, 0);
}

int kb_check_cancel(void)
{
	int k;
	if (!kb_poll(&k)) return 0;
	if ((k & 0xff) == 27 || ((k >> 8) & 0xff) == SCAN_F3)
	{
		kb_read();
		return 1;
	}
	return 0;
}

/* ---- DOS INT 21h wrappers ---- */

void dos_set_dta(struct DosDta* dta)
{
	__int21(0x1a00, 0, 0, (int)dta);
}

int dos_get_drive(void)
{
	return __int21(0x1900, 0, 0, 0) & 0xff;
}

int dos_set_drive(int drive)
{
	__int21(0x0e00, 0, 0, drive & 0xff);
	return dos_get_drive() == drive;
}

int dos_disk_free(int drive_1based, unsigned long* out_free)
{
	int ax;
	unsigned long spc;
	unsigned long avail;
	unsigned long bps;

	ax = __int21(0x3600, 0, 0, drive_1based & 0xff);
	if ((unsigned short)ax == 0xffff) return 0;
	spc = (unsigned long)(unsigned short)ax;
	avail = (unsigned long)(unsigned short)__bx;
	bps = (unsigned long)(unsigned short)__cx;
	if (out_free != (unsigned long*)0) *out_free = spc * avail * bps;
	return 1;
}

int dos_getcwd(int drive_1based, char* out)
{
	out[0] = 0;
	__int21si(0x4700, 0, 0, drive_1based & 0xff, (int)out);
	return __cf == 0;
}

int dos_chdir(const char* path)
{
	__int21(0x3b00, 0, 0, (int)path);
	return __cf == 0;
}

int dos_mkdir(const char* path)
{
	__int21(0x3900, 0, 0, (int)path);
	return __cf == 0;
}

int dos_rmdir(const char* path)
{
	__int21(0x3a00, 0, 0, (int)path);
	return __cf == 0;
}

int dos_delete(const char* path)
{
	__int21(0x4100, 0, 0, (int)path);
	return __cf == 0;
}

int dos_rename(const char* old_path, const char* new_path)
{
	__int21di(0x5600, 0, 0, (int)old_path, (int)new_path);
	return __cf == 0;
}

int dos_get_attr(const char* path, unsigned char* out_attr)
{
	__int21(0x4300, 0, 0, (int)path);
	if (__cf != 0) return 0;
	if (out_attr != (unsigned char*)0) *out_attr = (unsigned char)(__cx & 0xff);
	return 1;
}

int dos_set_attr(const char* path, unsigned char attr)
{
	__int21(0x4301, 0, attr & 0x27, (int)path);
	return __cf == 0;
}

int dos_open(const char* path, int mode)
{
	int h = __int21(0x3d00 | (mode & 3), 0, 0, (int)path);
	return __cf == 0 ? h : -1;
}

int dos_create(const char* path, unsigned char attr)
{
	int h = __int21(0x3c00, 0, attr & 0x27, (int)path);
	return __cf == 0 ? h : -1;
}

void dos_close(int handle)
{
	__int21(0x3e00, handle, 0, 0);
}

int dos_read(int handle, void* buf, int len)
{
	int n = __int21(0x3f00, handle, len, (int)buf);
	return __cf == 0 ? n : -1;
}

int dos_write(int handle, const void* buf, int len)
{
	int n = __int21(0x4000, handle, len, (int)buf);
	return __cf == 0 ? n : -1;
}

unsigned long dos_seek(int handle, unsigned long offset, int origin)
{
	int lo = __int21(0x4200 | (origin & 3), handle, (int)(offset >> 16), (int)(offset & 0xffff));
	if (__cf != 0) return 0xffffffffUL;
	return ((unsigned long)(unsigned short)__dx << 16) | (unsigned long)(unsigned short)lo;
}

int dos_get_ftime(int handle, unsigned short* date, unsigned short* time)
{
	__int21(0x5700, handle, 0, 0);
	if (__cf != 0) return 0;
	if (time != (unsigned short*)0) *time = (unsigned short)__cx;
	if (date != (unsigned short*)0) *date = (unsigned short)__dx;
	return 1;
}

int dos_set_ftime(int handle, unsigned short date, unsigned short time)
{
	__int21(0x5701, handle, (int)time, (int)date);
	return __cf == 0;
}

int dos_find_first(const char* pattern, int attr)
{
	__int21(0x4e00, 0, attr, (int)pattern);
	return __cf == 0;
}

int dos_find_next(void)
{
	__int21(0x4f00, 0, 0, 0);
	return __cf == 0;
}

void dos_get_volume_label(int drive, char* out)
{
	char pat[8];
	int i;
	int j = 0;

	out[0] = 0;
	pat[0] = (char)('A' + drive);
	pat[1] = ':';
	pat[2] = '\\';
	pat[3] = '*';
	pat[4] = '.';
	pat[5] = '*';
	pat[6] = 0;

	if (!dos_find_first(pat, ATTR_VOL)) return;
	for (;;)
	{
		if ((g_dta.attr & ATTR_VOL) != 0)
		{
			for (i = 0; g_dta.name[i] != 0 && j < 11; i = i + 1)
			{
				if (g_dta.name[i] == '.') continue;
				out[j] = g_dta.name[i];
				j = j + 1;
			}
			out[j] = 0;
			return;
		}
		if (!dos_find_next()) break;
	}
}

int dos_exec(const char* path, const char* tail)
{
	unsigned short params[7];
	unsigned short seg = __seg();
	unsigned short psp = __psp();

	params[0] = 0;
	params[1] = (unsigned short)(unsigned int)tail;
	params[2] = seg;
	params[3] = 0x5c;
	params[4] = psp;
	params[5] = 0x6c;
	params[6] = psp;
	__int21(0x4b00, (int)params, 0, (int)path);
	return __cf == 0;
}

unsigned int dos_free_mem_kb(void)
{
	__int21(0x4800, (int)0xffff, 0, 0);
	return (unsigned short)__bx / 64;
}

void dos_read_cmdline(char* out, int cap)
{
	unsigned char raw[128];
	int len;
	int i;
	int j = 0;

	__far_copy(__seg(), (unsigned int)raw, __psp(), 0x80, 128);
	len = raw[0] & 0x7f;
	for (i = 1; i <= len && j < cap - 1; i = i + 1)
	{
		if (raw[i] == 13 || raw[i] == 10 || raw[i] == 0) break;
		out[j] = (char)raw[i];
		j = j + 1;
	}
	out[j] = 0;
}

void dos_get_comspec(char* out, int cap)
{
	unsigned short env_seg = 0;
	unsigned char entry[128];
	unsigned int off = 0;

	x_strncpy(out, "C:\\COMMAND.COM", cap);
	__far_copy(__seg(), (unsigned int)&env_seg, __psp(), 0x2c, 2);
	if (env_seg == 0) return;

	while (off < 4096)
	{
		int len = 0;
		__far_copy(__seg(), (unsigned int)entry, env_seg, off, 128);
		if (entry[0] == 0) return;
		while (len < 127 && entry[len] != 0) len = len + 1;
		entry[len] = 0;
		if (len > 8 && x_upper((char)entry[0]) == 'C' && x_upper((char)entry[1]) == 'O' &&
		    x_upper((char)entry[2]) == 'M' && x_upper((char)entry[3]) == 'S' && x_upper((char)entry[4]) == 'P' &&
		    x_upper((char)entry[5]) == 'E' && x_upper((char)entry[6]) == 'C' && entry[7] == '=')
		{
			x_strncpy(out, (const char*)(entry + 8), cap);
			return;
		}
		off = off + (unsigned int)(len + 1);
	}
}
