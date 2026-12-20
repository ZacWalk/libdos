/* libdos by Zac Walker
 *
 * Boot mode: an IBM PC with no DOS mapped in, which loads a disk's boot sector and runs it on the emulated BIOS -
 * reading by CHS and by LBA, the BIOS's tables and its answers about the drives, the memory fitted, a floppy, writes
 * and a write-protected drive, a restart through FFFF:0000 - and ddc's __int13 builtin under the mapped DOS, which has
 * no disk. A drive is a dd_memory_file over memory from the test's tally. */

#include "machine-state.h"

#include "fake_host.h"
#include "suites.h"
#include "support.h"

#include <string.h>

/* A drive in memory. */
typedef struct ram_drive
{
	uint8_t* bytes;
	size_t size;
	dd_memory_file file;
} ram_drive;

static bool ram_drive_make(dd_test* t, ram_drive* d, size_t sectors)
{
	memset(d, 0, sizeof *d);
	d->size = sectors * DOS_SECTOR_SIZE;
	d->bytes = (uint8_t*)dd_alloc(t->alloc, d->size);
	if (!DD_EXPECT(t, d->bytes != NULL))
	{
		return false;
	}
	memset(d->bytes, 0, d->size);
	dd_memory_file_fixed(&d->file, dd_slice_u8_make(d->bytes, d->size), d->size);
	return true;
}

static void ram_drive_free(dd_test* t, ram_drive* d)
{
	dd_free(t->alloc, d->bytes, d->size);
	memset(d, 0, sizeof *d);
}

/* The drive's tables, whose ctx is its file: read and written, or read only. */
static dos_drive ram_drive_table(ram_drive* d, bool writable)
{
	dos_drive drive;
	drive.reader = dd_memory_file_reader(&d->file);
	drive.writer = dd_memory_file_writer(&d->file);
	if (!writable)
	{
		drive.writer.write_at = NULL;
	}
	drive.writer.resize = NULL;
	return drive;
}

/* Prints 'B', reads sector 2 by CHS and prints its first byte, asks for the LBA calls and prints BH (AAh if they are
   there), reads LBA 3 through the packet at 7C80h and prints its first byte, then halts. */
static void make_disk(ram_drive* d)
{
	// clang-format off
	static const uint8_t program[] = {
		0x31, 0xc0, 0x8e, 0xd8, 0x8e, 0xc0,       /* xor ax,ax / mov ds,ax / mov es,ax */
		0xb8, 0x42, 0x0e, 0xcd, 0x10,             /* mov ax,0E42h / int 10h */
		0xb8, 0x01, 0x02, 0xbb, 0x00, 0x06,       /* mov ax,0201h / mov bx,0600h */
		0xb9, 0x02, 0x00, 0xb6, 0x00, 0xcd, 0x13, /* mov cx,2 / mov dh,0 / int 13h */
		0xa0, 0x00, 0x06, 0xb4, 0x0e, 0xcd, 0x10, /* mov al,[0600h] / mov ah,0Eh / int 10h */
		0xb4, 0x41, 0xbb, 0xaa, 0x55, 0xcd, 0x13, /* mov ah,41h / mov bx,55AAh / int 13h */
		0x88, 0xf8, 0xb4, 0x0e, 0xcd, 0x10,       /* mov al,bh / mov ah,0Eh / int 10h */
		0xbe, 0x80, 0x7c, 0xb4, 0x42, 0xcd, 0x13, /* mov si,7C80h / mov ah,42h / int 13h */
		0xa0, 0x00, 0x08, 0xb4, 0x0e, 0xcd, 0x10, /* mov al,[0800h] / mov ah,0Eh / int 10h */
		0xf4, 0xeb, 0xfd,                         /* hlt / jmp $-1 */
	};
	// clang-format on
	static const uint8_t packet[16] = {0x10, 0, 1, 0, 0x00, 0x08, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0};
	memcpy(d->bytes, program, sizeof program);
	memcpy(d->bytes + 0x80, packet, sizeof packet);
	d->bytes[510] = 0x55;
	d->bytes[511] = 0xaa;
	d->bytes[512] = 'C';
	d->bytes[3 * 512] = 'D';
}

/* Runs the machine a thousand cycles at a time until the host has been shown characters characters, it stops, or 400
   turns pass. */
static void run_until_shown(dos_machine* m, const dos_fake_host* host, size_t characters)
{
	for (uint32_t i = 0; i < 400 && dos_fake_host_video(host).len < characters && !dos_machine_faulted(m); ++i)
	{
		(void)dos_machine_exec(m, 1000);
	}
}

/* Loads code at 2000:0000 and runs steps instructions of it with no timer tick in their midst. */
static void run_code(dos_machine* m, dd_view_u8 code, uint32_t steps)
{
	dos_test_load_code(m, code);
	m->pic.master.irr = 0;
	dos_test_step(m, steps);
}

static const dos_drive_geometry hard_geometry = {20, 16, 63};

/* What make_disk's program shows with no LBA calls: AH=41h leaves BH 55h, and AH=42h reads nothing. */
static const uint8_t chs_only[] = {'B', 'C', 'U', 0};

/* A machine booted from a hard disk made by make_disk, with host as its host: null when it cannot be made. */
static dos_machine* boot_hard_disk(dd_test* t, dos_fake_host* host, ram_drive* disk, bool extensions)
{
	if (!ram_drive_make(t, disk, (size_t)20 * 16 * 63))
	{
		return NULL;
	}
	make_disk(disk);
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return NULL;
	}
	const dos_host table = dos_fake_host_table(host);
	dos_machine_set_host(m, &table);
	const dos_drive drive = ram_drive_table(disk, true);
	DD_EXPECT_OK(t, dos_machine_attach_drive(m, 0x80, &drive, hard_geometry, extensions));
	return m;
}

static void test_hard_disk(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	ram_drive disk;
	memset(&disk, 0, sizeof disk);
	dos_machine* m = host != NULL ? boot_hard_disk(t, host, &disk, true) : NULL;
	if (m != NULL)
	{
		dos_machine_set_cpu_model(m, DOS_CPU_I8086);
		DD_EXPECT_OK(t, dos_machine_power_on(m, 0x80, NULL));
		run_until_shown(m, host, 4);
		/* The boot sector reads by CHS, finds the LBA calls and reads by LBA. */
		static const uint8_t shown[] = {'B', 'C', 0xaa, 'D'};
		DD_EXPECT(t, dos_test_same(dos_fake_host_video(host), dd_view_of(shown, sizeof shown)));
		/* Booted, no DOS and no mouse driver are mapped in. */
		DD_EXPECT(t, dos_read16(m, 0, 0x21 * 4) == 0 && dos_read16(m, 0, 0x21 * 4 + 2) == 0 &&
		                 dos_read16(m, 0, 0x33 * 4 + 2) == 0);
		/* The ROM is an IBM PC's, and INT 1Eh points at the diskette parameters. */
		DD_EXPECT(t, m->memory[0xffffe] == 0xff && memcmp(m->memory + 0xffff5, "10/27/82", 8) == 0);
		DD_EXPECT(t, dos_read16(m, 0, 0x1e * 4 + 2) == 0xf000 && m->memory[0xfefc7 + 4] == 9);
		/* The BIOS counts one hard disk and one floppy drive. */
		DD_EXPECT(t, dos_read8(m, DOS_BDA_SEGMENT, 0x75) == 1 && (dos_read16(m, DOS_BDA_SEGMENT, 0x10) & 0xc1) == 0x01);

		/* AH=08h gives the last cylinder, sector, head and the number of disks: mov ah,08h / mov dl,80h / int 13h /
		   hlt. */
		static const uint8_t parameters[] = {0xb4, 0x08, 0xb2, 0x80, 0xcd, 0x13, 0xf4};
		run_code(m, dd_view_of(parameters, sizeof parameters), 8);
		DD_EXPECT(t, dos_cpu_cx(&m->cpu) == 0x133f && dos_cpu_dx(&m->cpu) == 0x0f01 && !dos_cpu_cf(&m->cpu));

		/* INT 13h returns with interrupts on, called with them off: cli / mov ah,00h / mov dl,80h / int 13h / hlt. */
		static const uint8_t interrupts_off[] = {0xfa, 0xb4, 0x00, 0xb2, 0x80, 0xcd, 0x13, 0xf4};
		run_code(m, dd_view_of(interrupts_off, sizeof interrupts_off), 9);
		DD_EXPECT(t, dos_cpu_if(&m->cpu) && !dos_cpu_cf(&m->cpu));

		/* EDD's limit is 127 sectors: a packet asking for 128, and one asking for none, are refused - mov si,0100h /
		   mov ah,42h / mov dl,80h / int 13h / hlt. */
		static const uint8_t read_packet[] = {0xbe, 0x00, 0x01, 0xb4, 0x42, 0xb2, 0x80, 0xcd, 0x13, 0xf4};
		static const uint8_t counts[] = {128, 0};
		for (size_t i = 0; i < sizeof counts / sizeof counts[0]; ++i)
		{
			dos_test_load_code(m, dd_view_of(read_packet, sizeof read_packet));
			const uint8_t big[16] = {0x10, 0, counts[i], 0, 0x00, 0x08, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0};
			memcpy(m->memory + 0x20100, big, sizeof big);
			m->pic.master.irr = 0;
			dos_test_step(m, 10);
			DD_EXPECT(t, dos_cpu_ah(&m->cpu) == 0x01 && dos_cpu_cf(&m->cpu) && dos_read16(m, 0x2000, 0x102) == 0);
		}

		/* A jump to FFFF:0000, which is how FDISK restarts the machine, starts it again from the disk. */
		static const uint8_t restart[] = {0xea, 0x00, 0x00, 0xff, 0xff};
		run_code(m, dd_view_of(restart, sizeof restart), 2);
		DD_EXPECT(t, dos_cpu_cs(&m->cpu) == 0 && m->cpu.ip == 0x7c00 && m->memory[0x7c00] == 0x31);
	}
	dos_test_machine_free(t, m);
	ram_drive_free(t, &disk);
	dos_fake_host_destroy(host);
}

/* With the LBA calls switched off, AH=41h and AH=42h fail. */
static void test_no_extensions(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	ram_drive disk;
	memset(&disk, 0, sizeof disk);
	dos_machine* m = host != NULL ? boot_hard_disk(t, host, &disk, false) : NULL;
	if (m != NULL)
	{
		DD_EXPECT_OK(t, dos_machine_power_on(m, 0x80, NULL));
		run_until_shown(m, host, 4);
		DD_EXPECT(t, dos_test_same(dos_fake_host_video(host), dd_view_of(chs_only, sizeof chs_only)));
	}
	dos_test_machine_free(t, m);
	ram_drive_free(t, &disk);
	dos_fake_host_destroy(host);
}

/* A booted machine has 32 KB to 640 KB of memory: with 256 KB fitted INT 12h says so and nothing answers above it. */
static void test_memory_size(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	ram_drive disk;
	memset(&disk, 0, sizeof disk);
	dos_machine* m = host != NULL ? boot_hard_disk(t, host, &disk, true) : NULL;
	if (m != NULL)
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_set_memory_kb(m, 16));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_set_memory_kb(m, 704));
		DD_EXPECT_OK(t, dos_machine_set_memory_kb(m, 256));
		DD_EXPECT_OK(t, dos_machine_power_on(m, 0x80, NULL));
		/* mov ax,4000h / mov ds,ax / mov byte [0],55h / mov bl,[0] / int 12h / hlt */
		static const uint8_t probe[] = {0xb8, 0x00, 0x40, 0x8e, 0xd8, 0xc6, 0x06, 0x00, 0x00,
		                                0x55, 0x8a, 0x1e, 0x00, 0x00, 0xcd, 0x12, 0xf4};
		run_code(m, dd_view_of(probe, sizeof probe), 10);
		DD_EXPECT(t, dos_cpu_ax(&m->cpu) == 256 && dos_read16(m, DOS_BDA_SEGMENT, 0x13) == 256 &&
		                 dos_cpu_bl(&m->cpu) == 0xff);
	}
	dos_test_machine_free(t, m);
	ram_drive_free(t, &disk);
	dos_fake_host_destroy(host);
}

/* A floppy boots without the 55AAh signature, has CHS only, and AH=08h reports a 1.44 MB drive and its parameter
   table. */
static void test_floppy(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	ram_drive floppy;
	memset(&floppy, 0, sizeof floppy);
	dos_machine* m = NULL;
	if (host != NULL && ram_drive_make(t, &floppy, 2880))
	{
		make_disk(&floppy);
		floppy.bytes[510] = 0;
		floppy.bytes[511] = 0;
		m = dos_test_machine(t);
	}
	if (m != NULL)
	{
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		const dos_drive drive = ram_drive_table(&floppy, true);
		const dos_drive_geometry geometry = {80, 2, 18};
		DD_EXPECT_OK(t, dos_machine_attach_drive(m, 0x00, &drive, geometry, true));
		DD_EXPECT_OK(t, dos_machine_power_on(m, 0x00, NULL));
		run_until_shown(m, host, 4);
		DD_EXPECT(t, dos_test_same(dos_fake_host_video(host), dd_view_of(chs_only, sizeof chs_only)));

		/* mov ah,08h / mov dl,00h / int 13h / hlt */
		static const uint8_t parameters[] = {0xb4, 0x08, 0xb2, 0x00, 0xcd, 0x13, 0xf4};
		run_code(m, dd_view_of(parameters, sizeof parameters), 8);
		const dos_cpu_state* c = &m->cpu;
		DD_EXPECT(t, dos_cpu_bl(c) == 4 && dos_cpu_cx(c) == 0x4f12 && dos_cpu_dx(c) == 0x0101 &&
		                 dos_cpu_es(c) == 0xf000 && dos_cpu_di(c) == 0xefc7);
	}
	dos_test_machine_free(t, m);
	ram_drive_free(t, &floppy);
	dos_fake_host_destroy(host);
}

/* AH=03h writes a sector through the drive's writer; a drive with no write_at is write-protected, which INT 13h
   reports as a write fault. mov ax,0301h / mov bx,0100h / mov cx,0005h / mov dx,0080h / int 13h / hlt. */
static void test_writes(dd_test* t)
{
	static const uint8_t write[] = {0xb8, 0x01, 0x03, 0xbb, 0x00, 0x01, 0xb9, 0x05,
	                                0x00, 0xba, 0x80, 0x00, 0xcd, 0x13, 0xf4};
	for (int pass = 0; pass < 2; ++pass)
	{
		const bool writable = pass == 0;
		dos_fake_host* host = dos_fake_host_create(t);
		ram_drive disk;
		memset(&disk, 0, sizeof disk);
		dos_machine* m = NULL;
		if (host != NULL && ram_drive_make(t, &disk, (size_t)20 * 16 * 63))
		{
			make_disk(&disk);
			m = dos_test_machine(t);
		}
		if (m != NULL)
		{
			const dos_host table = dos_fake_host_table(host);
			dos_machine_set_host(m, &table);
			const dos_drive drive = ram_drive_table(&disk, writable);
			DD_EXPECT_OK(t, dos_machine_attach_drive(m, 0x80, &drive, hard_geometry, false));
			DD_EXPECT_OK(t, dos_machine_power_on(m, 0x80, NULL));
			run_until_shown(m, host, 4);
			dos_test_load_code(m, dd_view_of(write, sizeof write));
			memset(m->memory + 0x20100, 0x77, DOS_SECTOR_SIZE);
			m->pic.master.irr = 0;
			dos_test_step(m, 9);
			const uint8_t* sector = disk.bytes + 4 * DOS_SECTOR_SIZE;
			if (writable)
			{
				DD_EXPECT(t, dos_cpu_ah(&m->cpu) == 0 && !dos_cpu_cf(&m->cpu));
				DD_EXPECT(t, sector[0] == 0x77 && sector[DOS_SECTOR_SIZE - 1] == 0x77);
			}
			else
			{
				DD_EXPECT(t, dos_cpu_ah(&m->cpu) == 0xcc && dos_cpu_cf(&m->cpu));
				DD_EXPECT(t, sector[0] == 0 && sector[DOS_SECTOR_SIZE - 1] == 0);
			}
		}
		dos_test_machine_free(t, m);
		ram_drive_free(t, &disk);
		dos_fake_host_destroy(host);
	}
}

/* What powering on a machine with drive as its hard disk answers. */
static dd_status boot_from(dd_test* t, const dos_drive* drive)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_status status = dos_machine_attach_drive(m, 0x80, drive, hard_geometry, false);
	if (status == DD_OK)
	{
		dd_error error;
		memset(&error, 0, sizeof error);
		status = dos_machine_power_on(m, 0x80, &error);
		DD_EXPECT(t, status == DD_OK || dos_test_contains(dd_string_cstr(error.text), "nothing to boot"));
	}
	dos_test_machine_free(t, m);
	return status;
}

/* With no disk there is nothing to boot, and the reason comes back; a drive number or a geometry INT 13h cannot
   describe is refused. */
static void test_nothing_to_boot(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_power_on(m, 0x80, &error));
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(error.text), "nothing to boot"));
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(dos_machine_error(m)->text), "nothing to boot"));
	DD_EXPECT(t, dos_machine_faulted(m));

	ram_drive disk;
	if (ram_drive_make(t, &disk, 64))
	{
		const dos_drive drive = ram_drive_table(&disk, true);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_attach_drive(m, 0x05, &drive, hard_geometry, false));
		const dos_drive_geometry no_heads = {20, 0, 63};
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_attach_drive(m, 0x80, &drive, no_heads, false));
		const dos_drive_geometry too_many_sectors = {20, 16, 64};
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_attach_drive(m, 0x80, &drive, too_many_sectors, false));
		/* A table with no reader detaches the drive, whatever its geometry. */
		dos_drive none;
		memset(&none, 0, sizeof none);
		DD_EXPECT_OK(t, dos_machine_attach_drive(m, 0x80, &none, no_heads, false));

		/* A hard disk's boot record must end in 55h AAh: a blank disk has nothing to boot, and neither has one shorter
		   than a sector. */
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, boot_from(t, &drive));
		dd_memory_file cut;
		dd_memory_file_fixed(&cut, dd_slice_u8_make(disk.bytes, 100), 100);
		dos_drive short_drive = drive;
		short_drive.reader = dd_memory_file_reader(&cut);
		short_drive.writer = dd_memory_file_writer(&cut);
		short_drive.writer.resize = NULL;
		disk.bytes[510] = 0x55;
		disk.bytes[511] = 0xaa;
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, boot_from(t, &short_drive));
		ram_drive_free(t, &disk);
	}
	dos_test_machine_free(t, m);
}

/* ddc's INT 13h builtin, as DISKINFO uses it. Mapped, there is no disk: a reset works and anything else is a bad
   command, with the carry set. */
static void test_int13_program(dd_test* t)
{
	const dos_test_outcome out = dos_test_run(t, dos_test_program_for(t, "disk", DOS_TEST_8086),
	                                          dos_test_model(DOS_TEST_8086), NULL);
	DD_EXPECT(t, out.loaded && dos_test_contains(out.screen, "RF"));
}

/* A BIOS whose AH=08h changes DI, as one hands back a floppy's parameter table in ES:DI: the variables kept in SI and
   DI survive it. */
static void test_int13_keeps_di(dd_test* t)
{
	const dos_test_outcome out = dos_test_run(t, dos_test_program_for(t, "di", DOS_TEST_8086),
	                                          dos_test_model(DOS_TEST_8086), NULL);
	DD_EXPECT(t, out.loaded && dos_test_contains(out.screen, "D"));
}

static const dd_test_case cases[] = {
	{"hard_disk", test_hard_disk},
	{"no_extensions", test_no_extensions},
	{"memory_size", test_memory_size},
	{"floppy", test_floppy},
	{"writes", test_writes},
	{"nothing_to_boot", test_nothing_to_boot},
	{"int13_program", test_int13_program},
	{"int13_keeps_di", test_int13_keeps_di},
};

const dd_test_suite dos_boot_suite = {"boot", cases, sizeof cases / sizeof cases[0]};
