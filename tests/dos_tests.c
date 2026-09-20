/* libdos by Zac Walker
 *
 * The DOS personality: the memory chain and paths; the MZ and COM loader and the PSP, and damaged MZ headers and
 * overlays; programs that print, read lines and read keys; handles, the system file table and devices; COMMAND.COM /C
 * carried out natively, with redirection, PATH and a host's own programs; what a child is given; FCB name parsing;
 * redirected input; and searches. The programs written in C are built by ddc from tests/dos at build time and read from
 * the --data folder. */

#include "machine-state.h"

#include "fake_host.h"
#include "libdos/debug.h"
#include "suites.h"
#include "support.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static dd_string resolve(dos_machine* m, const char* path, dd_slice_u8 storage)
{
	return dos_resolve_path(m, dos_test_str(path), storage);
}

static void test_memory(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}

	/* Two blocks allocate without overlapping; a freed block is reused; a block shrinks. */
	uint16_t largest = 0;
	const uint16_t first = dos_alloc(m, 0x100, &largest);
	const uint16_t second = dos_alloc(m, 0x100, &largest);
	DD_EXPECT(t, first != 0 && second != 0);
	DD_EXPECT(t, second > first + 0x100);
	DD_EXPECT(t, dos_free(m, first));
	DD_EXPECT_EQ_U64(t, first, dos_alloc(m, 0x80, &largest));
	DD_EXPECT(t, dos_resize(m, second, 0x40, &largest));

	uint8_t storage[128];
	const dd_slice_u8 out = dd_slice_u8_make(storage, sizeof storage);
	DD_EXPECT_STR(t, "C:\\GAME.EXE", resolve(m, "GAME.EXE", out));                      /* a bare name, at the root */
	DD_EXPECT_STR(t, "C:\\DATA\\FILE.DAT", resolve(m, "sub\\..\\data\\file.dat", out)); /* ".." collapses */
	DD_EXPECT_STR(t, "A:\\X\\Y.Z", resolve(m, "A:\\X\\Y.Z", out));                      /* an explicit drive is kept */

	/* What CD and INT 21h AH=3Bh leave behind once a program is not at the root. */
	(void)snprintf(m->dos.cwd[2], sizeof m->dos.cwd[2], "%s", "\\GAMES");
	DD_EXPECT_STR(t, "C:\\GAMES\\WL.EXE", resolve(m, "wl.exe", out)); /* against the current directory */
	DD_EXPECT_STR(t, "C:\\GAMES\\*.*", resolve(m, "*.*", out));       /* a wildcard too */
	DD_EXPECT_STR(t, "C:\\", resolve(m, "..", out));                  /* ".." leaves it */
	DD_EXPECT_STR(t, "C:\\X.DAT", resolve(m, "\\X.DAT", out));        /* a rooted path ignores it */
	(void)snprintf(m->dos.cwd[2], sizeof m->dos.cwd[2], "%s", "\\");
	DD_EXPECT_STR(t, "C:\\GAME.EXE", resolve(m, "GAME.EXE", out)); /* CD \ leaves the root current */
	DD_EXPECT_STR(t, "1:\\FOO.TXT", resolve(m, "1:FOO.TXT", out)); /* a drive that is no letter indexes nothing */
	m->dos.cwd[2][0] = 0;
	dos_test_machine_free(t, m);

	/* A corrupted MCB that points at itself cannot hang dos_alloc. */
	dos_machine* corrupt = dos_test_machine(t);
	if (corrupt == NULL)
	{
		return;
	}
	dos_write8(corrupt, corrupt->dos.first_mcb, 0, 'M');
	dos_write16(corrupt, corrupt->dos.first_mcb, 1, 0x0008);
	dos_write16(corrupt, corrupt->dos.first_mcb, 3, 0xffff);
	DD_EXPECT_EQ_U64(t, 0, dos_alloc(corrupt, 0x10, &largest));
	dos_test_machine_free(t, corrupt);
}

static void put16(dd_slice_u8 image, size_t offset, uint16_t value)
{
	if (offset + 2 <= image.len)
	{
		image.p[offset] = (uint8_t)value;
		image.p[offset + 1] = (uint8_t)(value >> 8);
	}
}

/* A 48-byte MZ: a header of header_paragraphs, then mov ax,0000 / mov ah,4Ch / int 21h, and relocations entries from
   table on. The one at 2Ch, the file's last four bytes, relocates the word at offset 1 of the body. */
static void small_mz(dd_slice_u8 image, uint16_t relocations, uint16_t table, uint16_t header_paragraphs)
{
	memset(image.p, 0, image.len);
	image.p[0] = 'M';
	image.p[1] = 'Z';
	put16(image, 0x02, 48); /* bytes in the last block */
	put16(image, 0x04, 1);  /* blocks */
	put16(image, 0x06, relocations);
	put16(image, 0x08, header_paragraphs);
	put16(image, 0x0a, 0x10);   /* the least extra paragraphs */
	put16(image, 0x0c, 0xffff); /* the most */
	put16(image, 0x10, 0x0100); /* SP */
	put16(image, 0x18, table);
	image.p[0x20] = 0xb8; /* mov ax,0000, relocated */
	image.p[0x23] = 0xb4; /* mov ah,4Ch */
	image.p[0x24] = 0x4c;
	image.p[0x25] = 0xcd; /* int 21h */
	image.p[0x26] = 0x21;
	put16(image, 0x2c, 0x0001); /* offset 1 */
	put16(image, 0x2e, 0x0000); /* of the load segment */
}

/* Loads image into a machine of its own, and runs its first instruction: the status, the reason in error, and AX and
   the load segment afterwards. */
static dd_status load_small(dd_test* t, dd_view_u8 image, dd_error* error, uint16_t* ax, uint16_t* load_segment)
{
	*ax = 0;
	*load_segment = 0;
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(error, 0, sizeof *error);
	const dd_status status = dos_machine_load_program(m, image, dos_test_str("C:\\TEST.EXE"), dos_test_str(""), error);
	if (status == DD_OK)
	{
		*load_segment = m->dos.image_segment;
		dos_test_step(m, 1);
		*ax = dos_cpu_ax(&m->cpu);
	}
	dos_test_machine_free(t, m);
	return status;
}

/* MZ headers that say more than the file holds: one cut short, one longer than the file, and relocations past its end,
   of which only those the file holds are read. */
static void test_loader_damaged(dd_test* t)
{
	uint8_t image[48];
	const dd_slice_u8 mz = dd_slice_u8_make(image, sizeof image);
	dd_error error;
	uint16_t ax = 0;
	uint16_t load_segment = 0;

	small_mz(mz, 1, 0x2c, 2);
	DD_EXPECT_OK(t, load_small(t, dd_view_of(image, sizeof image), &error, &ax, &load_segment));
	DD_EXPECT(t, load_segment != 0 && ax == load_segment); /* the sound one: relocated */
	DD_EXPECT_STATUS(t, DD_MALFORMED, load_small(t, dd_view_u8_make(image, 12), &error, &ax, &load_segment));
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(error.text), "Truncated MZ header"));

	small_mz(mz, 1, 0x2c, 0x40); /* a header of 1024 bytes */
	DD_EXPECT_STATUS(t, DD_MALFORMED, load_small(t, dd_view_of(image, sizeof image), &error, &ax, &load_segment));
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(error.text), "Corrupt MZ header"));

	small_mz(mz, 3, 0x400, 2); /* a relocation table past the end of the file */
	DD_EXPECT_OK(t, load_small(t, dd_view_of(image, sizeof image), &error, &ax, &load_segment));
	DD_EXPECT_EQ_U64(t, 0, ax); /* mov ax,0000 was not relocated */

	small_mz(mz, 255, 0x2c, 2); /* room in the file for the first of 255 */
	DD_EXPECT_OK(t, load_small(t, dd_view_of(image, sizeof image), &error, &ax, &load_segment));
	DD_EXPECT(t, load_segment != 0 && ax == load_segment);
}

/* INT 21h AX=4B03h for the overlay at path, placed at 5000h:0000 and relocated by 1234h: whether it failed, with the
   error in AX. */
static bool overlay_fails(dos_machine* m, const char* path)
{
	const dd_string name = dos_test_str(path);
	for (size_t i = 0; i < name.len; ++i)
	{
		dos_write8(m, 0x2000, (uint16_t)i, name.p[i]);
	}
	dos_write8(m, 0x2000, (uint16_t)name.len, 0);
	dos_write16(m, 0x2000, 0x100, 0x5000); /* the segment */
	dos_write16(m, 0x2000, 0x102, 0x1234); /* the relocation factor */
	dos_cpu_set_ax(&m->cpu, 0x4b03);
	dos_cpu_set_ds(&m->cpu, 0x2000);
	dos_cpu_set_dx(&m->cpu, 0);
	dos_cpu_set_es(&m->cpu, 0x2000);
	dos_cpu_set_bx(&m->cpu, 0x100);
	/* The service writes its status into an IRET frame. */
	dos_cpu_set_ss(&m->cpu, 0x3000);
	dos_cpu_set_sp(&m->cpu, 0x100);
	dos_write16(m, 0x3000, 0x104, 0);
	(void)dos_interrupt(m, 0x21);
	return (dos_read16(m, 0x3000, 0x104) & DOS_FLAG_CF) != 0;
}

/* AX=4B03h reads an overlay's MZ header as the loader reads a program's: placed and relocated, one longer than its
   file refused, one too short for a header copied as a binary overlay, and relocations past the file not read. */
static void test_overlay(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		uint8_t image[48];
		const dd_slice_u8 mz = dd_slice_u8_make(image, sizeof image);
		small_mz(mz, 1, 0x2c, 2);
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\GOOD.OVL", dd_view_of(image, sizeof image)));
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\CUT.OVL", dd_view_u8_make(image, 12)));
		small_mz(mz, 255, 0x2c, 2);
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\MANY.OVL", dd_view_of(image, sizeof image)));
		small_mz(mz, 1, 0x2c, 0x40);
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\LONG.OVL", dd_view_of(image, sizeof image)));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		static const uint8_t com[] = {0xcd, 0x20, 0x90, 0x90};
		DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
		                                         dos_test_str(""), NULL));

		DD_EXPECT(t, !overlay_fails(m, "C:\\GOOD.OVL"));
		DD_EXPECT(t, dos_read8(m, 0x5000, 0) == 0xb8 && dos_read16(m, 0x5000, 1) == 0x1234); /* placed, relocated */
		DD_EXPECT(t, !overlay_fails(m, "C:\\MANY.OVL"));
		DD_EXPECT_EQ_U64(t, 0x1234, dos_read16(m, 0x5000, 1)); /* by the one entry the file holds */
		DD_EXPECT(t, overlay_fails(m, "C:\\LONG.OVL"));
		DD_EXPECT_EQ_U64(t, 0x0b, dos_cpu_ax(&m->cpu)); /* a bad format */
		DD_EXPECT(t, !overlay_fails(m, "C:\\CUT.OVL"));
		DD_EXPECT(t, dos_read8(m, 0x5000, 0) == 'M' && dos_read8(m, 0x5000, 11) == 0); /* copied as it is */
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

static void test_loader(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}

	/* A minimal MZ with one relocation, so a correct load shows in the segment the program reads back. */
	uint8_t image[64];
	memset(image, 0, sizeof image);
	const dd_slice_u8 mz = dd_slice_u8_make(image, sizeof image);
	image[0] = 'M';
	image[1] = 'Z';
	put16(mz, 0x02, 39);     /* bytes in the last block */
	put16(mz, 0x04, 1);      /* blocks */
	put16(mz, 0x06, 1);      /* relocations */
	put16(mz, 0x08, 2);      /* header paragraphs */
	put16(mz, 0x0a, 0x10);   /* the least extra paragraphs */
	put16(mz, 0x0c, 0xffff); /* the most */
	put16(mz, 0x0e, 0x0000); /* SS */
	put16(mz, 0x10, 0x0100); /* SP */
	put16(mz, 0x14, 0x0000); /* IP */
	put16(mz, 0x16, 0x0000); /* CS */
	put16(mz, 0x18, 0x001c); /* the relocation table */
	put16(mz, 0x1c, 0x0001); /* the relocation's offset */
	put16(mz, 0x1e, 0x0000); /* and segment */
	image[0x20] = 0xb8;      /* mov ax,0000, relocated */
	image[0x23] = 0xb4;      /* mov ah,4Ch */
	image[0x24] = 0x4c;
	image[0x25] = 0xcd; /* int 21h */
	image[0x26] = 0x21;
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_u8_make(image, 39), dos_test_str("C:\\TEST.EXE"),
	                                         dos_test_str(""), NULL));
	const uint16_t load_segment = m->dos.image_segment;
	DD_EXPECT_EQ_U64(t, load_segment, dos_cpu_cs(&m->cpu));         /* CS points at the image */
	DD_EXPECT_EQ_U64(t, m->dos.psp_segment, dos_cpu_ds(&m->cpu));   /* DS at the PSP */
	DD_EXPECT_EQ_U64(t, 0xcd, dos_read8(m, m->dos.psp_segment, 0)); /* which starts with INT 20h */
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, load_segment, dos_cpu_ax(&m->cpu)); /* the relocation was applied */

	/* A COM loads at PSP:0100 with all four segments equal. */
	static const uint8_t com[] = {0xb8, 0x21, 0x43, 0xcd, 0x20};
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\TEST.COM"),
	                                         dos_test_str(""), NULL));
	DD_EXPECT_EQ_U64(t, 0x100, m->cpu.ip);
	DD_EXPECT_EQ_U64(t, dos_cpu_ds(&m->cpu), dos_cpu_cs(&m->cpu));

	/* An MZ header whose minimum allocation overflows 16-bit paragraphs is refused cleanly, and says why. */
	uint8_t huge[64];
	memset(huge, 0, sizeof huge);
	huge[0] = 'M';
	huge[1] = 'Z';
	huge[0x02] = 64;
	huge[0x04] = 1;
	huge[0x08] = 2;
	huge[0x0a] = 0xff;
	huge[0x0b] = 0xff;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status refused = dos_machine_load_program(m, dd_view_of(huge, sizeof huge), dos_test_str("C:\\HUGE.EXE"),
	                                                   dos_test_str(""), &error);
	DD_EXPECT(t, refused != DD_OK);
	DD_EXPECT_STATUS(t, refused, error.status);
	DD_EXPECT(t, error.text[0] != 0);
	DD_EXPECT(t, dos_machine_exited(m));
	DD_EXPECT_STATUS(t, refused, dos_machine_error(m)->status);
	dos_test_machine_free(t, m);
}

/* mov ah,9 / mov dx,010Ch / int 21h / mov ax,4C00h / int 21h / "HELLO$" */
// clang-format off
static const uint8_t hello_com[] = {
	0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
	'H', 'E', 'L', 'L', 'O', '$'
};
// clang-format on

static void test_program_run(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(hello_com, sizeof hello_com), dos_test_str("C:\\HELLO.COM"),
	                                         dos_test_str(""), NULL));
	(void)dos_machine_exec(m, 200000);
	DD_EXPECT(t, dos_machine_exited(m));
	DD_EXPECT_EQ_U64(t, 0, dos_machine_exit_code(m));
	DD_EXPECT(t, !dos_machine_faulted(m));
	DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "HELLO")); /* INT 21h AH=09h reached the screen */
	dos_test_machine_free(t, m);
}

/* INT 21h AH=0Ah spans one call per key. A second read into the same buffer starts empty rather than after the first,
   and Enter echoes only the carriage return, as DOS does. The program reads a line into the buffer at 0123h twice,
   then writes the second with AH=40h. */
static void test_line_input(dd_test* t)
{
	// clang-format off
	static const uint8_t com[35 + 1 + 22] = {
		0xba, 0x23, 0x01, 0xb4, 0x0a, 0xcd, 0x21, 0xba, 0x23, 0x01, 0xb4, 0x0a, 0xcd, 0x21,
		0xb4, 0x40, 0xbb, 0x01, 0x00, 0x8a, 0x0e, 0x24, 0x01, 0xb5, 0x00, 0xba, 0x25, 0x01,
		0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
		20, /* the buffer's capacity; its count and its text follow */
	};
	// clang-format on
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\READ.COM"),
	                                         dos_test_str(""), NULL));
	static const dos_machine_key typed[] = {
		DOS_KEY_A, DOS_KEY_B, DOS_KEY_C, DOS_KEY_ENTER, DOS_KEY_X, DOS_KEY_Y, DOS_KEY_ENTER,
	};
	for (size_t i = 0; i < sizeof typed / sizeof typed[0]; ++i)
	{
		dos_test_press(m, typed[i], 2);
	}
	dos_test_frames_until_exit(m, 10);
	DD_EXPECT(t, dos_machine_exited(m)); /* both lines were read */
	const dd_string screen = dos_test_screen(t, m);
	DD_EXPECT(t, screen.len >= 3 && memcmp(screen.p, "xyc", 3) == 0); /* Enter echoes CR and no LF */
	DD_EXPECT(t, !dos_test_contains(screen, "abcxy"));                /* the second read starts empty */
	dos_test_machine_free(t, m);
}

/* DOS's character input hands over an extended key in two calls: 0, then the scancode, as a C program's getch() reads
   arrows and F-keys. Three reads with AH=08h, stored at 0200h, 0201h and 0202h. */
static void test_console_keys(dd_test* t)
{
	// clang-format off
	static const uint8_t com[] = {
		0xb4, 0x08, 0xcd, 0x21, 0xa2, 0x00, 0x02,
		0xb4, 0x08, 0xcd, 0x21, 0xa2, 0x01, 0x02,
		0xb4, 0x08, 0xcd, 0x21, 0xa2, 0x02, 0x02,
		0xb8, 0x00, 0x4c, 0xcd, 0x21,
	};
	// clang-format on
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\GETCH.COM"),
	                                         dos_test_str(""), NULL));
	const uint16_t psp = m->dos.psp_segment;
	dos_test_press(m, DOS_KEY_F1, 2);
	dos_test_press(m, DOS_KEY_A, 2);
	dos_test_frames_until_exit(m, 4);
	DD_EXPECT(t, dos_machine_exited(m));                 /* two keys answer three reads */
	DD_EXPECT_EQ_U64(t, 0x00, dos_read8(m, psp, 0x200)); /* an extended key reads as 0 first */
	DD_EXPECT_EQ_U64(t, 0x3b, dos_read8(m, psp, 0x201)); /* then as its scancode */
	DD_EXPECT_EQ_U64(t, 'a', dos_read8(m, psp, 0x202));  /* and the next key follows it */
	dos_test_machine_free(t, m);
}

/* A COM program and an EXE both get all the memory there is, and PSP:0002 says so. */
static void test_psp_memory(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const uint8_t com[] = {0xcd, 0x20, 0x90, 0x90}; /* INT 20h, padded to the 4 bytes a program has at least */
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
	                                         dos_test_str(""), NULL));
	uint16_t psp = m->dos.psp_segment;
	DD_EXPECT_EQ_U64(t, (uint16_t)(psp + dos_read16(m, (uint16_t)(psp - 1), 3)), dos_read16(m, psp, 2));

	uint8_t exe[0x22];
	memset(exe, 0, sizeof exe);
	static const uint8_t header[] = {'M', 'Z', 0x22, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x10, 0x00, 0xff, 0xff};
	memcpy(exe, header, sizeof header);
	exe[0x20] = 0xcd;
	exe[0x21] = 0x20;
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(exe, sizeof exe), dos_test_str("C:\\T.EXE"),
	                                         dos_test_str(""), NULL));
	psp = m->dos.psp_segment;
	DD_EXPECT_EQ_U64(t, (uint16_t)(psp + dos_read16(m, (uint16_t)(psp - 1), 3)), dos_read16(m, psp, 2));
	DD_EXPECT(t, dos_read16(m, psp, 2) > 0x9000); /* an EXE asking for everything gets everything */
	dos_test_machine_free(t, m);
}

/* The handle table in each PSP and the system file table behind it, devices by name, and names cut to 8.3. */
static void test_handles(dd_test* t)
{
	const dd_view_u8 image = dos_test_program(t, "handles-8086.com");
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (image.len != 0 && host != NULL && m != NULL)
	{
		const dos_host table = dos_fake_host_table(host);
		DD_EXPECT(t, dos_test_run_on(m, image, &table));
		/* A duplicated handle and a forced one share the file and its position. */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\OUT.TXT", "ABCD"));
		DD_EXPECT(t, dos_fake_host_has_file(host, "C:\\LONGFILE.TEX")); /* a created name is cut to 8.3 */
		DD_EXPECT(t, !dos_fake_host_has_file(host, "C:\\NUL"));         /* NUL is the device, in any directory */
		uint32_t open = 0;
		for (size_t i = 0; i < DOS_MAX_FILES; ++i)
		{
			open += m->dos.files[i].references > 0 && !m->dos.files[i].permanent ? 1u : 0u;
		}
		DD_EXPECT_EQ_U64(t, 0, open); /* a program's files are all closed when it ends */
		DD_EXPECT_EQ_U64(t, 0, dos_fake_host_open_files(host));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* A file opened in a directory that is not there is path not found, not file not found; and a file renamed while open
   is known to the system file table by its new name, so its date and time are its own. */
static void test_rename_open(dd_test* t)
{
	static const uint8_t program[0x60] = {
		0xba,         0x30, 0x01, /* mov dx,NOPE\X.TXT */
		0xb8,         0x00, 0x3d, /* mov ax,3D00h */
		0xcd,         0x21,       /* int 21h */
		0xa3,         0x50, 0x01, /* mov [150h],ax */
		0xba,         0x40, 0x01, /* mov dx,A.TXT */
		0xb8,         0x00, 0x3d, /* mov ax,3D00h */
		0xcd,         0x21,       /* int 21h */
		0xa3,         0x52, 0x01, /* mov [152h],ax */
		0xba,         0x40, 0x01, /* mov dx,A.TXT */
		0xbf,         0x48, 0x01, /* mov di,C.TXT */
		0xb4,         0x56,       /* mov ah,56h */
		0xcd,         0x21,       /* int 21h */
		0xeb,         0xfe,       /* jmp $ */
		[0x30] = 'N', 'O',  'P',  'E', '\\', 'X',          '.', 'T', 'X', 'T', 0, [0x40] = 'A',
		'.',          'T',  'X',  'T', 0,    [0x48] = 'C', '.', 'T', 'X', 'T', 0,
	};
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\A.TXT", "aa"));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		if (DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(program, sizeof program),
		                                             dos_test_str("C:\\TEST.COM"), dos_test_str(""), NULL)))
		{
			dos_test_frames(m, 5);
			const uint16_t psp = m->dos.psp_segment;
			DD_EXPECT_EQ_U64(t, 3, dos_read16(m, psp, 0x150));
			DD_EXPECT(t, dos_fake_host_has_file(host, "C:\\C.TXT") && !dos_fake_host_has_file(host, "C:\\A.TXT"));
			const uint8_t file = dos_handle_file(m, dos_read16(m, psp, 0x152));
			if (DD_EXPECT(t, file != DOS_NO_FILE))
			{
				DD_EXPECT(t, strcmp(m->dos.files[file].path, "C:\\C.TXT") == 0);
			}
		}
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* COMMAND.COM /C, carried out natively: built-in commands, redirection, a program found along PATH and its exit code,
   a host's own program, and the console a host takes over. */
static void test_command_line(dd_test* t)
{
	const dd_view_u8 kid = dos_test_program(t, "kid-8086.com");
	const dd_view_u8 image = dos_test_program(t, "command-8086.com");
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (kid.len != 0 && image.len != 0 && host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\A.TXT", "aa"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\B.TXT", "bb"));
		DD_EXPECT(t, dos_fake_host_add_directory(host, "C:\\BIN"));
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\BIN\\KID.COM", kid));
		DD_EXPECT(t, dos_fake_host_add_native(host, "TOOL", 7));
		dos_fake_host_take_console(host, true);
		/* A PATH longer than 512 bytes: BIN is the last directory, so KID is found only if the whole value is read. */
		char long_path[600];
		(void)snprintf(long_path, sizeof long_path, "PATH=C:\\%0*d;C:\\BIN", 560, 0);
		const dd_string variables[] = {dos_test_str("COMSPEC=C:\\COMMAND.COM"), dos_test_str(long_path)};
		const dd_view_string environment = {variables, sizeof variables / sizeof variables[0]};
		DD_EXPECT_OK(t, dos_machine_set_environment(m, environment));
		const dos_host table = dos_fake_host_table(host);
		DD_EXPECT(t, dos_test_run_on(m, image, &table));
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\HELLO.TXT", "hello\r\n")); /* ECHO redirected to a file */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\D.TXT", "aabb"));          /* COPY /B joins files, REN renames */
		DD_EXPECT(t, !dos_fake_host_has_file(host, "C:\\A.TXT") && !dos_fake_host_has_file(host, "C:\\C.TXT"));
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\E.TXT", "yes\r\n")); /* IF EXIST runs the rest of the line */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\F.TXT", "bb"));      /* IF NOT EXIST, and TYPE redirected */
		/* A program found along PATH gets its tail and its redirection. */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\KID.TXT", " one two"));
		/* The exit codes of a program, a host's program and a bad command reach the caller. */
		DD_EXPECT_STR(t,
		              "        1 File(s) copied\r\n37Bad command or file name\r\n1Command nesting limit exceeded\r\n",
		              dos_fake_host_console(host));
		DD_EXPECT_STR(t, " x", dos_fake_host_native_tail(host)); /* a host's own program gets the command tail */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\NEST.TXT", "one\r\ntwo\r\n"));
		DD_EXPECT(t, !dos_fake_host_has_file(host, "C:\\DEEP.TXT"));
		DD_EXPECT_EQ_U64(t, 0, m->exit_code);
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* ECHO's delimiter, >> after the ^Z COPY leaves, and DEL asking before it empties a directory - with no answer to
   read, it does not. */
static void test_command_line_more(dd_test* t)
{
	const dd_view_u8 image = dos_test_program(t, "command2-8086.com");
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (image.len != 0 && host != NULL && m != NULL)
	{
		static const char response[] = "a.obj\r\n\x1a";
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\X.RSP", dd_view_u8_make((const uint8_t*)response, 8)));
		DD_EXPECT(t, dos_fake_host_add_directory(host, "C:\\KEEP"));
		DD_EXPECT(t, dos_fake_host_add_directory(host, "C:\\GONE"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\KEEP\\A.TXT", "a"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\GONE\\B.TXT", "b"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\YES.TXT", "y\r\n"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\A.LOG", "1"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\B.LOG", "2"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\TARGET.TXT", "keep"));
		dos_fake_host_take_console(host, true);
		char long_entry[700];
		(void)snprintf(long_entry, sizeof long_entry, "LONG=%0*d", 600, 0); /* a variable longer than 512 bytes */
		const dd_string variables[] = {dos_test_str("COMSPEC=C:\\COMMAND.COM"), dos_test_str(long_entry)};
		const dd_view_string environment = {variables, 2};
		DD_EXPECT_OK(t, dos_machine_set_environment(m, environment));
		const dos_host table = dos_fake_host_table(host);
		DD_EXPECT(t, dos_test_run_on(m, image, &table));
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\DOT.TXT", ".done\r\n"));        /* a delimiter after a blank */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\BLANK.TXT", "\r\n"));           /* ECHO. prints an empty line */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\X.RSP", "a.obj\r\ny.obj\r\n")); /* >> appends over a ^Z */
		/* A join with a missing source leaves its target alone; a join onto one of its own sources is refused. */
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\TARGET.TXT", "keep"));
		DD_EXPECT(t, dos_test_contains(dos_fake_host_console(host), "File not found"));
		DD_EXPECT(t, dos_test_contains(dos_fake_host_console(host), "File cannot be copied onto itself"));
		char set_output[800];
		(void)snprintf(set_output, sizeof set_output, "COMSPEC=C:\\COMMAND.COM\r\n%s\r\n", long_entry);
		DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\ENV.TXT", set_output)); /* SET shows each variable whole */
		/* DEL *.* asks first, and does nothing without a yes. */
		DD_EXPECT(t, dos_fake_host_has_file(host, "C:\\KEEP\\A.TXT"));
		DD_EXPECT(t, dos_test_contains(dos_fake_host_console(host), "All files in directory will be deleted!"));
		DD_EXPECT(t, !dos_fake_host_has_file(host, "C:\\GONE\\B.TXT")); /* DEL of a directory empties it after a yes */
		/* DEL of some files does not ask. */
		DD_EXPECT(t, !dos_fake_host_has_file(host, "C:\\A.LOG") && !dos_fake_host_has_file(host, "C:\\B.LOG"));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* Without a host that has taken it, the console is the screen. */
static void test_console_screen(dd_test* t)
{
	const dd_view_u8 image = dos_test_program(t, "screen-8086.com");
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (image.len != 0 && host != NULL && m != NULL)
	{
		const dos_host table = dos_fake_host_table(host);
		DD_EXPECT(t, dos_test_run_on(m, image, &table));
		DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "on the screen"));
		DD_EXPECT_EQ_U64(t, 0, dos_fake_host_console(host).len);
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* What a child is given: its own copy of the environment, with its path at the end. */
static void test_environment(dd_test* t)
{
	const dd_view_u8 waits = dos_test_program(t, "waits-8086.com");
	const dd_view_u8 image = dos_test_program(t, "envparent-8086.com");
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (waits.len != 0 && image.len != 0 && host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_directory(host, "C:\\SUB"));
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\SUB\\WAITS.COM", waits));
		const dd_string variables[] = {dos_test_str("COMSPEC=C:\\COMMAND.COM"), dos_test_str("TOOL=1")};
		const dd_view_string environment = {variables, sizeof variables / sizeof variables[0]};
		DD_EXPECT_OK(t, dos_machine_set_environment(m, environment));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		DD_EXPECT_OK(t, dos_machine_load_program(m, image, dos_test_str("C:\\TEST.COM"), dos_test_str(""), NULL));
		dos_test_frames(m, 20);

		const uint16_t child = m->dos.psp_segment;
		const uint16_t child_environment = dos_read16(m, child, 0x2c);
		const uint16_t parent_environment = dos_read16(m, dos_read16(m, child, 0x16), 0x2c);
		/* The strings, each ended by a line feed here, up to the empty one that ends them. */
		char strings[512];
		size_t length = 0;
		uint16_t offset = 0;
		while (offset < 400 && length < sizeof strings &&
		       !(dos_read8(m, child_environment, offset) == 0 && length > 0 && strings[length - 1] == '\n'))
		{
			const uint8_t ch = dos_read8(m, child_environment, offset);
			++offset;
			strings[length++] = ch == 0 ? '\n' : (char)ch;
		}
		uint8_t path[64];
		const dd_string child_path = dos_read_string(m, child_environment, (uint16_t)(offset + 3),
		                                             dd_slice_u8_make(path, sizeof path), 0);
		DD_EXPECT(t, child_environment != parent_environment); /* a child gets its own copy */
		DD_EXPECT(t, dos_test_contains(dd_string_make((const uint8_t*)strings, length), "TOOL=1"));
		DD_EXPECT_STR(t, "C:\\SUB\\WAITS.COM", child_path); /* and its own path after them */
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* AH=47h gives the directory with no drive and no leading backslash. */
static void test_current_directory(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_directory(host, "C:\\SUB"));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		static const uint8_t com[] = {0xcd, 0x20, 0x90,
		                              0x90}; /* INT 20h, padded to the 4 bytes a program has at least */
		DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
		                                         dos_test_str(""), NULL));
		DD_EXPECT_OK(t, dos_machine_set_current_directory(m, dos_test_str("C:\\SUB")));
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_set_current_directory(m, dos_test_str("C:\\NOPE")));
		dos_cpu_set_ah(&m->cpu, 0x47);
		dos_cpu_set_dl(&m->cpu, 0);
		dos_cpu_set_ds(&m->cpu, 0x2000);
		dos_cpu_set_si(&m->cpu, 0);
		/* The service writes its answer and the status into an IRET frame. */
		dos_cpu_set_ss(&m->cpu, 0x3000);
		dos_cpu_set_sp(&m->cpu, 0x100);
		(void)dos_interrupt(m, 0x21);
		uint8_t text[64];
		DD_EXPECT_STR(t, "SUB", dos_read_string(m, 0x2000, 0, dd_slice_u8_make(text, sizeof text), 0));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* What AH=29h made of a name: AL, how far it went, and the FCB. */
typedef struct parsed_name
{
	uint8_t al;
	uint16_t used;
	uint8_t fcb[16];
} parsed_name;

/* Parses name with flags into an FCB that starts out holding drive 3, FOO.BAK and FFh in bytes 0Ch-0Fh. */
static parsed_name parse_name(dos_machine* m, const char* name, uint8_t flags)
{
	static const uint8_t before[16] = {3,   'F', 'O', 'O', ' ',  ' ',  ' ',  ' ',
	                                   ' ', 'B', 'A', 'K', 0xff, 0xff, 0xff, 0xff};
	parsed_name out;
	const size_t length = strlen(name);
	for (size_t i = 0; i <= length; ++i)
	{
		dos_write8(m, 0x2000, (uint16_t)i, (uint8_t)name[i]);
	}
	for (uint16_t i = 0; i < 16; ++i)
	{
		dos_write8(m, 0x2000, (uint16_t)(0x100 + i), before[i]);
	}
	dos_cpu_set_ax(&m->cpu, (uint16_t)(0x2900 | flags));
	dos_cpu_set_ds(&m->cpu, 0x2000);
	dos_cpu_set_si(&m->cpu, 0);
	dos_cpu_set_es(&m->cpu, 0x2000);
	dos_cpu_set_di(&m->cpu, 0x100);
	(void)dos_interrupt(m, 0x21);
	for (uint16_t i = 0; i < 16; ++i)
	{
		out.fcb[i] = dos_read8(m, 0x2000, (uint16_t)(0x100 + i));
	}
	out.used = dos_cpu_si(&m->cpu);
	out.al = dos_cpu_al(&m->cpu);
	return out;
}

/* The FCB's eleven bytes of name and extension are these. */
static bool fcb_named(const parsed_name* p, const char* eleven)
{
	return memcmp(p->fcb + 1, eleven, 11) == 0;
}

/* AH=29h: the drive, the name and the extension, padded with spaces. */
static void test_parse_name(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const uint8_t com[] = {0xcd, 0x20, 0x90, 0x90}; /* INT 20h, padded to the 4 bytes a program has at least */
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
	                                         dos_test_str(""), NULL));
	static const uint8_t zeros[4] = {0, 0, 0, 0};

	/* A drive, a name and a wildcard, and the wildcard reported; the four bytes after the extension cleared. */
	parsed_name p = parse_name(m, " a:file.t*", 1);
	DD_EXPECT(t, p.al == 1 && p.fcb[0] == 1 && fcb_named(&p, "FILE    T??"));
	DD_EXPECT(t, memcmp(p.fcb + 12, zeros, 4) == 0);
	/* Blanks and tabs are passed even without AL bit 0. */
	p = parse_name(m, " \tfoo.txt", 0);
	DD_EXPECT(t, p.al == 0 && fcb_named(&p, "FOO     TXT") && p.used == 9);
	/* A given extension is padded with blanks, not merged with the default. */
	p = parse_name(m, "foo.c", 0x0e);
	DD_EXPECT(t, p.al == 0 && p.fcb[0] == 3 && fcb_named(&p, "FOO     C  "));
	/* With no extension given, the default stays. */
	p = parse_name(m, "bar", 0x0e);
	DD_EXPECT(t, p.al == 0 && fcb_named(&p, "BAR     BAK"));
	/* A dot with nothing after it blanks the extension. */
	p = parse_name(m, "bar.", 0x0e);
	DD_EXPECT(t, p.al == 0 && fcb_named(&p, "BAR        "));
	/* AL bit 0 passes one separator among the blanks. */
	p = parse_name(m, " ; x.y", 1);
	DD_EXPECT(t, p.al == 0 && fcb_named(&p, "X       Y  "));
	/* A bad drive is reported and passed over. */
	p = parse_name(m, "1:x", 0);
	DD_EXPECT(t, p.al == 0xff && p.used == 3 && fcb_named(&p, "X          "));
	/* A long name and extension are cut, and the rest passed over. */
	p = parse_name(m, "verylongname.text", 0);
	DD_EXPECT(t, p.al == 0 && fcb_named(&p, "VERYLONGTEX") && p.used == 17);
	dos_test_machine_free(t, m);
}

/* Runs a program from tests/dos on host, which takes the console. */
static void run_with_console(dd_test* t, const char* program, dos_fake_host* host)
{
	const dd_view_u8 image = dos_test_program(t, program);
	dos_machine* m = dos_test_machine(t);
	if (image.len != 0 && m != NULL)
	{
		dos_fake_host_take_console(host, true);
		const dos_host table = dos_fake_host_table(host);
		DD_EXPECT(t, dos_test_run_on(m, image, &table));
	}
	dos_test_machine_free(t, m);
}

/* Standard input redirected to a file: the input status calls say there is nothing more at its end, so emptying the
   keyboard with while (kbhit()) getch() stops there. */
static void test_redirected_input(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	if (host != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\IN.TXT", "abc"));
		run_with_console(t, "drain-8086.com", host);
		/* AH=0Bh, AX=4406h and AH=06h find the end of redirected input. */
		DD_EXPECT_STR(t, "E", dos_fake_host_console(host));
	}
	dos_fake_host_destroy(host);
}

/* A program walking a directory, which for each name it finds also asks after other files and abandons that search:
   its own walk is stepped all along, so it is never the one given up. */
static void test_directory_walk(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	if (host != NULL)
	{
		for (uint32_t i = 0; i < 31; ++i)
		{
			char name[32];
			(void)snprintf(name, sizeof name, "C:\\F%" PRIu32 ".TXT", i);
			DD_EXPECT(t, dos_fake_host_add_text(host, name, "t"));
		}
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\ONE.DAT", "d"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\TWO.DAT", "d"));
		run_with_console(t, "walk-8086.com", host);
		DD_EXPECT_STR(t, "W", dos_fake_host_console(host));
	}
	dos_fake_host_destroy(host);
}

/* A program that only asks whether files exist never finishes its searches; the host still does not run out of them,
   and no more are left open than DOS keeps. */
static void test_abandoned_searches(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	if (host != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\ONE.TXT", "1"));
		DD_EXPECT(t, dos_fake_host_add_text(host, "C:\\TWO.TXT", "2"));
		run_with_console(t, "probe-8086.com", host);
		DD_EXPECT_STR(t, "Y", dos_fake_host_console(host));
		DD_EXPECT(t, dos_fake_host_open_searches(host) <= DOS_MAX_SEARCHES);
	}
	dos_fake_host_destroy(host);
}

/* The free paragraphs and the largest free block, as the debugger reports them. */
static void free_memory(dos_machine* m, uint16_t* free_paragraphs, uint16_t* largest)
{
	dos_debug_state state;
	dos_debug_capture(m, &state);
	*free_paragraphs = state.free_paragraphs;
	*largest = state.largest_block;
}

/* A block is the size asked for, and the free block left after it is a block of its own even when it is empty: a
   request one paragraph short of a free block leaves none, and a block grown to one paragraph short of the free space
   after it leaves none either. */
static void test_memory_fit(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	uint16_t largest = 0;
	const uint16_t first = dos_alloc(m, 0x8fdd, &largest); /* leaves a free block of 20h paragraphs */
	DD_EXPECT(t, first != 0);
	const uint16_t exact = dos_alloc(m, 0x1f, &largest); /* one short of that block */
	DD_EXPECT(t, exact != 0);
	DD_EXPECT_EQ_U64(t, 0x1f, dos_read16(m, (uint16_t)(exact - 1), 3)); /* the block is 1Fh paragraphs */
	DD_EXPECT_EQ_U64(t, 0, dos_read16(m, (uint16_t)(exact + 0x1f), 3)); /* and the block after it is empty */
	DD_EXPECT(t, dos_free(m, exact));                                   /* it merges with that empty block */
	/* Free, the two make 20h paragraphs: the first block grows to one short of them, and keeps its name. */
	dos_write8(m, (uint16_t)(first - 1), 8, 'X');
	DD_EXPECT(t, dos_resize(m, first, 0x8ffd, &largest));
	DD_EXPECT_EQ_U64(t, 0x8ffd, dos_read16(m, (uint16_t)(first - 1), 3));
	DD_EXPECT_EQ_U64(t, 'X', dos_read8(m, (uint16_t)(first - 1), 8));
	DD_EXPECT_EQ_U64(t, 0, dos_read16(m, (uint16_t)(first + 0x8ffd), 3));
	dos_test_machine_free(t, m);
}

/* A segment is a block only when the chain holds its control block: a byte inside a block that reads as one does not
   make a block, so it can be neither freed nor resized. */
static void test_memory_refused(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	uint16_t largest = 0;
	const uint16_t block = dos_alloc(m, 0x20, &largest);
	DD_EXPECT(t, block != 0);
	dos_write8(m, (uint16_t)(block + 1), 0, 'M'); /* a control block's type, inside the block */
	DD_EXPECT(t, !dos_free(m, (uint16_t)(block + 2)));
	DD_EXPECT(t, !dos_resize(m, (uint16_t)(block + 2), 0x40, &largest));
	DD_EXPECT(t, dos_free(m, block)); /* the block itself is still one */
	dos_test_machine_free(t, m);
}

/* A process that ends gives back every block it owns, however many it made: the walk covers the whole chain. */
static void test_memory_chain(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	uint16_t free_before = 0;
	uint16_t largest_before = 0;
	free_memory(m, &free_before, &largest_before);
	static const uint8_t com[] = {0xcd, 0x20, 0x90, 0x90};
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
	                                         dos_test_str(""), NULL));
	uint16_t largest = 0;
	DD_EXPECT(t, dos_resize(m, m->dos.psp_segment, 0x100, &largest)); /* the program keeps 100h paragraphs */
	/* Each zero-size block costs a paragraph for its control block, and the program owns every one of the 600. */
	uint32_t made = 0;
	while (made < 600 && dos_alloc(m, 0, &largest) != 0)
	{
		++made;
	}
	DD_EXPECT_EQ_U64(t, 600, made);
	(void)dos_interrupt(m, 0x20);
	DD_EXPECT(t, dos_machine_exited(m));
	uint16_t free_after = 0;
	uint16_t largest_after = 0;
	free_memory(m, &free_after, &largest_after);
	DD_EXPECT_EQ_U64(t, free_before, free_after); /* all of it is free again */
	DD_EXPECT_EQ_U64(t, largest_before, largest_after);
	dos_test_machine_free(t, m);
}

/* Loads image as C:\TEST.EXE on m: its status, with the reason in error. */
static dd_status load_exe(dos_machine* m, dd_view_u8 image, dd_error* error)
{
	memset(error, 0, sizeof *error);
	return dos_machine_load_program(m, image, dos_test_str("C:\\TEST.EXE"), dos_test_str(""), error);
}

/* The paragraphs of the program's block: from its PSP to the end PSP:0002 names. */
static uint16_t program_paragraphs(dos_machine* m)
{
	const uint16_t psp = m->dos.psp_segment;
	return (uint16_t)(dos_read16(m, psp, 2) - psp);
}

/* What mz_build writes: the extra paragraphs asked for, SS:SP and CS:IP as given, and up to four relocations as
   (offset, segment) pairs. */
typedef struct mz_spec
{
	uint16_t min_alloc;
	uint16_t max_alloc;
	uint16_t ss;
	uint16_t sp;
	uint16_t cs;
	uint16_t ip;
	uint16_t relocations;
	uint16_t pairs[4][2];
} mz_spec;

/* A 64-byte MZ: a header of two paragraphs, a body of code (mov ax,0000 / mov ah,4Ch / int 21h), and the relocation
   table at 30h. The image is two paragraphs. */
static void mz_build(dd_slice_u8 image, const mz_spec* spec)
{
	memset(image.p, 0, image.len);
	image.p[0] = 'M';
	image.p[1] = 'Z';
	put16(image, 0x02, 64); /* bytes in the last block */
	put16(image, 0x04, 1);  /* blocks */
	put16(image, 0x06, spec->relocations);
	put16(image, 0x08, 2); /* header paragraphs */
	put16(image, 0x0a, spec->min_alloc);
	put16(image, 0x0c, spec->max_alloc);
	put16(image, 0x0e, spec->ss);
	put16(image, 0x10, spec->sp);
	put16(image, 0x14, spec->ip);
	put16(image, 0x16, spec->cs);
	put16(image, 0x18, 0x30); /* the relocation table */
	image.p[0x20] = 0xb8;
	image.p[0x23] = 0xb4;
	image.p[0x24] = 0x4c;
	image.p[0x25] = 0xcd;
	image.p[0x26] = 0x21;
	for (uint16_t i = 0; i < spec->relocations && i < 4; ++i)
	{
		put16(image, 0x30 + 4u * i, spec->pairs[i][0]);
		put16(image, 0x32 + 4u * i, spec->pairs[i][1]);
	}
}

/* The extra paragraphs an MZ asks for over its PSP and image: the block is the minimum, or the maximum when that much
   is free; FFFFh asks for all of the largest free block, and a maximum below the minimum is raised to it. A minimum the
   largest free block cannot meet refuses the load, rather than taking less. */
static void test_loader_alloc(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	uint16_t free_fresh = 0;
	uint16_t largest_fresh = 0;
	free_memory(m, &free_fresh, &largest_fresh);
	uint8_t image[64];
	const dd_slice_u8 mz = dd_slice_u8_make(image, sizeof image);
	dd_error error;
	mz_spec spec = {.min_alloc = 0x10, .max_alloc = 0x100, .sp = 0x100};

	mz_build(mz, &spec); /* the PSP and the image take 12h paragraphs, and the maximum asks for 100h more */
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, 0x112, program_paragraphs(m));

	spec.max_alloc = 0; /* no maximum: the minimum alone */
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, 0x22, program_paragraphs(m));

	spec.min_alloc = 0x40; /* a maximum below the minimum is raised to it */
	spec.max_alloc = 0x10;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, 0x52, program_paragraphs(m));

	spec.min_alloc = 0x10;
	/* FFFFh asks for all of the largest free block, and so does a maximum past what is free. */
	spec.max_alloc = 0xffff;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	const uint16_t all = program_paragraphs(m);
	DD_EXPECT(t, all > 0x8000);
	spec.max_alloc = 0xfff0;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, all, program_paragraphs(m));

	/* A minimum of exactly what is free loads; one paragraph more is refused, and nothing is left allocated. */
	spec.min_alloc = (uint16_t)(all - 0x12);
	spec.max_alloc = 0;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, all, program_paragraphs(m));
	spec.min_alloc = (uint16_t)(all - 0x11);
	mz_build(mz, &spec);
	DD_EXPECT_STATUS(t, DD_LIMIT, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(error.text), "Not enough memory"));
	uint16_t free_now = 0;
	uint16_t largest_now = 0;
	free_memory(m, &free_now, &largest_now);
	DD_EXPECT_EQ_U64(t, free_fresh, free_now);
	spec.min_alloc = 0x9000;
	mz_build(mz, &spec);
	DD_EXPECT_STATUS(t, DD_LIMIT, load_exe(m, dd_view_of(image, sizeof image), &error));
	dos_test_machine_free(t, m);
}

/* Loads a parent that keeps 200h paragraphs, leaves a hole of 80h paragraphs ahead of a block of 100h it keeps, and
   leaves everything after them free: returns the block kept. */
static uint16_t fragment_memory(dd_test* t, dos_machine* m)
{
	static const uint8_t com[] = {0xcd, 0x20, 0x90, 0x90};
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\PARENT.COM"),
	                                         dos_test_str(""), NULL));
	uint16_t largest = 0;
	DD_EXPECT(t, dos_resize(m, m->dos.psp_segment, 0x200, &largest));
	const uint16_t hole = dos_alloc(m, 0x80, &largest);
	const uint16_t kept = dos_alloc(m, 0x100, &largest);
	DD_EXPECT(t, hole != 0 && kept != 0 && dos_free(m, hole));
	return kept;
}

/* INT 21h AX=4B00h on the program at path, with no environment of its own and an empty tail: whether the call failed,
   and AX, the error, when it did. A child that loads leaves the processor at its entry. */
static bool exec_fails(dos_machine* m, const char* path, uint16_t* error)
{
	const dd_string name = dos_test_str(path);
	for (size_t i = 0; i < name.len; ++i)
	{
		dos_write8(m, 0x2000, (uint16_t)i, name.p[i]);
	}
	dos_write8(m, 0x2000, (uint16_t)name.len, 0);
	/* The parameter block at 2000:0100 names no environment, and the tail at 2000:0120, which is empty. */
	dos_write16(m, 0x2000, 0x100, 0);
	dos_write16(m, 0x2000, 0x102, 0x120);
	dos_write16(m, 0x2000, 0x104, 0x2000);
	dos_write8(m, 0x2000, 0x120, 0);
	dos_cpu_set_ax(&m->cpu, 0x4b00);
	dos_cpu_set_ds(&m->cpu, 0x2000);
	dos_cpu_set_dx(&m->cpu, 0);
	dos_cpu_set_es(&m->cpu, 0x2000);
	dos_cpu_set_bx(&m->cpu, 0x100);
	/* The service writes its status into an IRET frame. */
	dos_cpu_set_ss(&m->cpu, 0x3000);
	dos_cpu_set_sp(&m->cpu, 0x100);
	dos_write16(m, 0x3000, 0x104, 0);
	(void)dos_interrupt(m, 0x21);
	*error = dos_cpu_ax(&m->cpu);
	return (dos_read16(m, 0x3000, 0x104) & DOS_FLAG_CF) != 0;
}

/* An executable and a COM file that a parent runs get the largest free block, not the first that holds their minimum:
   a hole ahead of the big block is passed over. An executable whose minimum no free block holds is refused, and what
   EXEC made for it is given back. */
static void test_loader_largest(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		static const uint8_t com[] = {0xcd, 0x20, 0x90, 0x90};
		uint8_t exe[64];
		uint8_t big[64];
		mz_spec spec = {.min_alloc = 0x10, .max_alloc = 0xffff, .sp = 0x100};
		mz_build(dd_slice_u8_make(exe, sizeof exe), &spec);
		spec.min_alloc = 0x9000;
		mz_build(dd_slice_u8_make(big, sizeof big), &spec);
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\CHILD.COM", dd_view_of(com, sizeof com)));
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\CHILD.EXE", dd_view_of(exe, sizeof exe)));
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\BIG.EXE", dd_view_of(big, sizeof big)));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);

		const char* const children[] = {"C:\\CHILD.COM", "C:\\CHILD.EXE"};
		for (size_t i = 0; i < sizeof children / sizeof children[0]; ++i)
		{
			const uint16_t kept = fragment_memory(t, m);
			uint16_t error = 0;
			DD_EXPECT(t, !exec_fails(m, children[i], &error));
			DD_EXPECT_EQ_U64(t, 1, m->dos.exec_depth);
			DD_EXPECT(t, m->dos.psp_segment > kept);                           /* past the hole, and the block kept */
			DD_EXPECT_EQ_U64(t, 0x9fff, dos_read16(m, m->dos.psp_segment, 2)); /* and it has all the memory after */
		}

		(void)fragment_memory(t, m);
		uint16_t free_before = 0;
		uint16_t largest_before = 0;
		free_memory(m, &free_before, &largest_before);
		uint16_t error = 0;
		DD_EXPECT(t, exec_fails(m, "C:\\BIG.EXE", &error));
		DD_EXPECT_EQ_U64(t, 0x08, error); /* out of memory */
		uint16_t free_after = 0;
		uint16_t largest_after = 0;
		free_memory(m, &free_after, &largest_after);
		DD_EXPECT_EQ_U64(t, free_before, free_after);
		DD_EXPECT_EQ_U64(t, largest_before, largest_after);
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* A relocation patches a word of the program's own block. One that straddles the block's end, lies past it, or lies in
   the control block before it would change memory the program does not own, so the load is refused. A segment that
   wraps past FFFFh wraps as DOS's 16-bit arithmetic does, and so can land inside the block. */
static void test_loader_relocations(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	uint16_t free_fresh = 0;
	uint16_t largest_fresh = 0;
	free_memory(m, &free_fresh, &largest_fresh);
	uint8_t image[64];
	const dd_slice_u8 mz = dd_slice_u8_make(image, sizeof image);
	dd_error error;
	mz_spec spec = {.min_alloc = 0x10, .max_alloc = 0x10, .sp = 0x100};
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	const uint16_t psp = m->dos.psp_segment;
	const uint16_t load = (uint16_t)(psp + 0x10);
	DD_EXPECT_EQ_U64(t, 0x22, program_paragraphs(m)); /* the block ends 22h paragraphs past the PSP */

	/* The block's last word, which lies inside it: applied. */
	spec.relocations = 1;
	spec.pairs[0][0] = 0x011e;
	spec.pairs[0][1] = 0x0000;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, load, dos_read16(m, (uint16_t)(psp + 0x21), 0x0e));

	/* Outside the block: a word straddling its end, one past it, and one in the control block before it. */
	static const uint16_t outside[][2] = {{0x011f, 0x0000}, {0x0200, 0x0000}, {0x0000, 0xffef}};
	for (size_t i = 0; i < sizeof outside / sizeof outside[0]; ++i)
	{
		spec.pairs[0][0] = outside[i][0];
		spec.pairs[0][1] = outside[i][1];
		mz_build(mz, &spec);
		DD_EXPECT_STATUS(t, DD_MALFORMED, load_exe(m, dd_view_of(image, sizeof image), &error));
		DD_EXPECT(t, dos_test_contains(dd_string_cstr(error.text), "Corrupt MZ relocation"));
		uint16_t free_now = 0;
		uint16_t largest_now = 0;
		free_memory(m, &free_now, &largest_now);
		DD_EXPECT_EQ_U64(t, free_fresh, free_now); /* the block and the environment are given back */
	}

	/* The segment 0FFF1h plus the load wraps to the PSP's next paragraph, so the word lands inside the block. */
	spec.pairs[0][0] = 0x0120;
	spec.pairs[0][1] = 0xfff1;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, load, dos_read16(m, (uint16_t)(psp + 1), 0x120));
	dos_test_machine_free(t, m);
}

/* A stack and an entry point are segments as the processor holds them: past FFFFh they wrap, and SP is taken as the
   header gives it. Neither need lie in the block, as DOS allows, so a header that puts them outside it still loads. */
static void test_loader_stack(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	uint8_t image[64];
	const dd_slice_u8 mz = dd_slice_u8_make(image, sizeof image);
	dd_error error;
	mz_spec spec = {.min_alloc = 0x10, .max_alloc = 0x10, .sp = 0x100};
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	const uint16_t psp = m->dos.psp_segment;

	spec.ss = 0xfff0;
	spec.sp = 0;
	spec.cs = 0xfff2;
	spec.ip = 5;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, psp, dos_cpu_ss(&m->cpu)); /* FFF0h past the load wraps to the PSP */
	DD_EXPECT_EQ_U64(t, 0, dos_cpu_sp(&m->cpu));
	DD_EXPECT_EQ_U64(t, (uint16_t)(psp + 2), dos_cpu_cs(&m->cpu)); /* and FFF2h wraps to two paragraphs on */
	DD_EXPECT_EQ_U64(t, 5, m->cpu.ip);

	spec.ss = 0x8000; /* outside the block, where DOS would put it too */
	spec.sp = 0x100;
	spec.cs = 0;
	spec.ip = 0;
	mz_build(mz, &spec);
	DD_EXPECT_OK(t, load_exe(m, dd_view_of(image, sizeof image), &error));
	DD_EXPECT_EQ_U64(t, (uint16_t)(psp + 0x8010), dos_cpu_ss(&m->cpu));
	DD_EXPECT_EQ_U64(t, 0x100, dos_cpu_sp(&m->cpu));
	dos_test_machine_free(t, m);
}

static const dd_test_case cases[] = {
	{"memory", test_memory},
	{"loader", test_loader},
	{"loader_damaged", test_loader_damaged},
	{"overlay", test_overlay},
	{"program_run", test_program_run},
	{"line_input", test_line_input},
	{"console_keys", test_console_keys},
	{"psp_memory", test_psp_memory},
	{"handles", test_handles},
	{"rename_open", test_rename_open},
	{"command_line", test_command_line},
	{"command_line_more", test_command_line_more},
	{"console_screen", test_console_screen},
	{"environment", test_environment},
	{"current_directory", test_current_directory},
	{"parse_name", test_parse_name},
	{"redirected_input", test_redirected_input},
	{"directory_walk", test_directory_walk},
	{"abandoned_searches", test_abandoned_searches},
	{"memory_fit", test_memory_fit},
	{"memory_refused", test_memory_refused},
	{"memory_chain", test_memory_chain},
	{"loader_alloc", test_loader_alloc},
	{"loader_largest", test_loader_largest},
	{"loader_relocations", test_loader_relocations},
	{"loader_stack", test_loader_stack},
};

const dd_test_suite dos_dos_suite = {"dos", cases, sizeof cases / sizeof cases[0]};
