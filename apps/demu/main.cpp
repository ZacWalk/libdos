// libdos by Zac Walker
//
// Command line driver: runs the behavioural test suite; inspects,
// disassembles and headlessly runs DOS executables; and compiles C for DOS
// with ddc, which it embeds.

#include "cli.h"

#include "machine.h"
#include "debug.h"
#include "folder-host.h"
#include "disk-image.h"

#include <ddc.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

FILE* open_file(const char* path, const char* mode)
{
#ifdef _MSC_VER
	FILE* file = nullptr;
	return fopen_s(&file, path, mode) == 0 ? file : nullptr;
#else
	return std::fopen(path, mode);
#endif
}

bool same_text(const char* a, const char* b)
{
	for (; *a != 0 && *b != 0; ++a, ++b)
		if (std::toupper(static_cast<unsigned char>(*a)) != std::toupper(static_cast<unsigned char>(*b))) return false;
	return *a == *b;
}

namespace
{
	int checks = 0;
	int failures = 0;

	// Room for a path on either system.
	constexpr int path_size = 4096;

	using moment = std::chrono::steady_clock::time_point;

	moment now()
	{
		return std::chrono::steady_clock::now();
	}

	double milliseconds_since(moment started)
	{
		return std::chrono::duration<double, std::milli>(now() - started).count();
	}

	void check(bool condition, const char* name)
	{
		++checks;
		if (!condition)
		{
			++failures;
			printf("FAIL  %s\n", name);
		}
	}

	void check_equal(uint32_t actual, uint32_t expected, const char* name)
	{
		++checks;
		if (actual != expected)
		{
			++failures;
			printf("FAIL  %s: got %04X, expected %04X\n", name, actual, expected);
		}
	}

	// A folder of the host's own, made for one test or one benchmark run and
	// removed after it.
	class scratch_folder
	{
	public:
		scratch_folder()
		{
			std::error_code error;
			const std::filesystem::path temp = std::filesystem::temp_directory_path(error);
			const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
			for (int attempt = 0; attempt < 100 && !error && path_.empty(); ++attempt)
			{
				const std::filesystem::path candidate = temp / ("libdos-host-" + std::to_string(stamp) + "-" +
				                                                std::to_string(attempt));
				if (std::filesystem::create_directory(candidate, error)) path_ = candidate;
			}
		}

		~scratch_folder()
		{
			if (path_.empty()) return;
			// A read-only file in it would stop the removal on Windows.
			std::error_code error;
			for (const auto& entry : std::filesystem::recursive_directory_iterator(path_, error))
				std::filesystem::permissions(entry.path(), std::filesystem::perms::owner_write,
				                             std::filesystem::perm_options::add, error);
			std::filesystem::remove_all(path_, error);
		}

		scratch_folder(const scratch_folder&) = delete;
		scratch_folder& operator=(const scratch_folder&) = delete;

		const std::filesystem::path& path() const { return path_; }

	private:
		std::filesystem::path path_;
	};

	void check_text(const std::string& actual, const std::string& expected, const char* name)
	{
		++checks;
		if (actual != expected)
		{
			++failures;
			printf("FAIL  %s: got \"%s\", expected \"%s\"\n", name, actual.c_str(), expected.c_str());
		}
	}

	bool read_file(const char* path, uint8_t*& data, uint32_t& size)
	{
		FILE* file = open_file(path, "rb");
		if (file == nullptr) return false;
		fseek(file, 0, SEEK_END);
		const long length = ftell(file);
		fseek(file, 0, SEEK_SET);
		if (length <= 0)
		{
			fclose(file);
			return false;
		}
		data = new uint8_t[size_t(length)];
		size = uint32_t(fread(data, 1, size_t(length), file));
		fclose(file);
		if (size > 0) return true;
		delete[] data;
		data = nullptr;
		return false;
	}

	void split_path(const char* path, char* directory, int directory_size, char* name, int name_size)
	{
		const char* last = path;
		for (const char* p = path; *p != 0; ++p)
			if (*p == '\\' || *p == '/') last = p + 1;
		const int length = int(last - path);
		if (length == 0) snprintf(directory, size_t(directory_size), ".");
		else snprintf(directory, size_t(directory_size), "%.*s", length - 1 > 0 ? length - 1 : 1, path);
		snprintf(name, size_t(name_size), "%s", last);
	}

	// Writes the current frame as a 24-bit BMP, which is the only practical way
	// to check a graphics mode from a script.
	bool write_bmp(const char* path, const uint32_t* pixels, int width, int height)
	{
		FILE* file = open_file(path, "wb");
		if (file == nullptr) return false;

		const int row_bytes = (width * 3 + 3) & ~3;
		const uint32_t image_size = uint32_t(row_bytes * height);
		const uint32_t file_size = 54 + image_size;
		uint8_t header[54] = {};
		header[0] = 'B';
		header[1] = 'M';
		memcpy(header + 2, &file_size, 4);
		const uint32_t offset = 54;
		memcpy(header + 10, &offset, 4);
		const uint32_t info_size = 40;
		memcpy(header + 14, &info_size, 4);
		memcpy(header + 18, &width, 4);
		memcpy(header + 22, &height, 4);
		header[26] = 1;
		header[28] = 24;
		memcpy(header + 34, &image_size, 4);
		fwrite(header, 1, sizeof(header), file);

		uint8_t* row = new uint8_t[size_t(row_bytes)]();
		for (int y = height - 1; y >= 0; --y)
		{
			for (int x = 0; x < width; ++x)
			{
				const uint32_t pixel = pixels[y * width + x];
				row[x * 3 + 0] = uint8_t(pixel);
				row[x * 3 + 1] = uint8_t(pixel >> 8);
				row[x * 3 + 2] = uint8_t(pixel >> 16);
			}
			fwrite(row, 1, size_t(row_bytes), file);
		}
		delete[] row;
		fclose(file);
		return true;
	}

	bool write_wav(const char* path, const int16_t* samples, uint32_t count)
	{
		FILE* file = open_file(path, "wb");
		if (file == nullptr) return false;

		const uint32_t data_size = count * 2;
		const uint32_t file_size = 36 + data_size;
		const uint32_t format_size = 16;
		const uint16_t pcm = 1, channels = 1, bits = 16, align = 2;
		const uint32_t rate = sound_sample_rate;
		const uint32_t byte_rate = rate * align;
		fwrite("RIFF", 1, 4, file);
		fwrite(&file_size, 4, 1, file);
		fwrite("WAVEfmt ", 1, 8, file);
		fwrite(&format_size, 4, 1, file);
		fwrite(&pcm, 2, 1, file);
		fwrite(&channels, 2, 1, file);
		fwrite(&rate, 4, 1, file);
		fwrite(&byte_rate, 4, 1, file);
		fwrite(&align, 2, 1, file);
		fwrite(&bits, 2, 1, file);
		fwrite("data", 1, 4, file);
		fwrite(&data_size, 4, 1, file);
		fwrite(samples, 2, count, file);
		fclose(file);
		return true;
	}

	// Types one character on the emulated keyboard. Going through machine_key
	// rather than the BIOS buffer means a program reading raw scancodes sees
	// what it expects.
	machine_key key_from_char(char c)
	{
		if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
		const char* const rows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
		const machine_key first[3] = {machine_key::q, machine_key::a, machine_key::z};
		for (int row = 0; row < 3; ++row)
		{
			const char* at = strchr(rows[row], c);
			if (at != nullptr) return machine_key(int(first[row]) + int(at - rows[row]));
		}
		static const char digit_row[] = "1234567890";
		const char* digits = strchr(digit_row, c);
		if (digits != nullptr && c != 0) return machine_key(int(machine_key::num1) + int(digits - digit_row));
		switch (c)
		{
		case ' ': return machine_key::space;
		case '\n':
		case '\r': return machine_key::enter;
		case 27: return machine_key::escape;
		default: return machine_key::none;
		}
	}

	// Loads a block of machine code at 2000:0000 and points the CPU at it.
	void load_code(machine& m, const uint8_t* code, uint32_t length)
	{
		machine_state& s = m.state();
		for (uint32_t i = 0; i < length; ++i) s.memory[0x20000 + i] = code[i];
		s.cpu.set_cs(0x2000);
		s.cpu.ip = 0;
		s.cpu.set_ds(0x2000);
		s.cpu.set_es(0x2000);
		s.cpu.set_ss(0x3000);
		s.cpu.set_sp(0xfffe);
		s.cpu.flags = 0x0202;
		s.cpu.halted = false;
	}

	void step(machine& m, int count)
	{
		for (int i = 0; i < count; ++i) cpu_step(m.state());
	}

	void test_cpu()
	{
		machine m;

		{
			// mov ax,1234h / mov bx,1111h / add ax,bx
			const uint8_t code[] = {0xb8, 0x34, 0x12, 0xbb, 0x11, 0x11, 0x01, 0xd8};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0x2345, "add ax,bx");
		}

		{
			// mov al,0FFh / add al,1  -> zero, carry, aux carry
			const uint8_t code[] = {0xb0, 0xff, 0x04, 0x01};
			load_code(m, code, sizeof(code));
			step(m, 2);
			const cpu_state& c = m.state().cpu;
			check_equal(c.al(), 0x00, "add al,1 result");
			check(c.cf() && c.zf() && (c.flags & flag_af) != 0, "add al,1 flags");
		}

		{
			// mov ax,8000h / sub ax,1 -> overflow set, sign clear
			const uint8_t code[] = {0xb8, 0x00, 0x80, 0x2d, 0x01, 0x00};
			load_code(m, code, sizeof(code));
			step(m, 2);
			const cpu_state& c = m.state().cpu;
			check_equal(c.ax(), 0x7fff, "sub ax,1 result");
			check(c.of() && !c.sf(), "sub ax,1 overflow");
		}

		{
			// mov ax,0FFFFh / mov bx,2 / mul bx -> dx:ax = 0001:FFFE
			const uint8_t code[] = {0xb8, 0xff, 0xff, 0xbb, 0x02, 0x00, 0xf7, 0xe3};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0xfffe, "mul low word");
			check_equal(m.state().cpu.dx(), 0x0001, "mul high word");
		}

		{
			// mov ax,000Ah / cwd / mov bx,3 / idiv bx -> ax = 3, dx = 1
			const uint8_t code[] = {0xb8, 0x0a, 0x00, 0x99, 0xbb, 0x03, 0x00, 0xf7, 0xfb};
			load_code(m, code, sizeof(code));
			step(m, 4);
			check_equal(m.state().cpu.ax(), 3, "idiv quotient");
			check_equal(m.state().cpu.dx(), 1, "idiv remainder");
		}

		{
			// mov cx,4 / mov al,55h / rep stosb, then check memory
			const uint8_t code[] = {0xb9, 0x04, 0x00, 0xb0, 0x55, 0xbf, 0x00, 0x10, 0xfc, 0xf3, 0xaa};
			load_code(m, code, sizeof(code));
			step(m, 9);
			machine_state& s = m.state();
			check_equal(s.memory[0x21000], 0x55, "rep stosb first byte");
			check_equal(s.memory[0x21003], 0x55, "rep stosb last byte");
			check_equal(s.memory[0x21004], 0x00, "rep stosb stopped");
			check_equal(s.cpu.cx(), 0, "rep stosb count");
		}

		{
			// pusha / popa round trip (80186)
			const uint8_t code[] = {0xb8, 0x11, 0x11, 0x60, 0xb8, 0x22, 0x22, 0x61};
			load_code(m, code, sizeof(code));
			step(m, 4);
			check_equal(m.state().cpu.ax(), 0x1111, "pusha/popa restores ax");
		}

		{
			// mov ax,4 / shl ax,3 (80186 immediate form)
			const uint8_t code[] = {0xb8, 0x04, 0x00, 0xc1, 0xe0, 0x03};
			load_code(m, code, sizeof(code));
			step(m, 2);
			check_equal(m.state().cpu.ax(), 32, "shl ax,imm8");
		}

		{
			// mov ax,0FFFFh / sar ax,1 keeps the sign
			const uint8_t code[] = {0xb8, 0xff, 0xff, 0xd1, 0xf8};
			load_code(m, code, sizeof(code));
			step(m, 2);
			check_equal(m.state().cpu.ax(), 0xffff, "sar sign extension");
		}

		{
			// call/ret through the stack
			const uint8_t code[] = {0xe8, 0x03, 0x00, 0xb8, 0x01, 0x00, 0xb8, 0x02, 0x00, 0xc3};
			load_code(m, code, sizeof(code));
			step(m, 3); // call, mov ax,2, ret
			check_equal(m.state().cpu.ip, 3, "ret returns to the caller");
			check_equal(m.state().cpu.ax(), 2, "call reached the target");
		}

		{
			// les bx,[si] loads both halves
			machine_state& s = m.state();
			const uint8_t code[] = {0xbe, 0x00, 0x20, 0xc4, 0x1c};
			load_code(m, code, sizeof(code));
			s.memory[0x22000] = 0x34;
			s.memory[0x22001] = 0x12;
			s.memory[0x22002] = 0x00;
			s.memory[0x22003] = 0xb8;
			step(m, 2);
			check_equal(s.cpu.bx(), 0x1234, "les offset");
			check_equal(s.cpu.es(), 0xb800, "les segment");
		}
	}

	// The 80386 instructions a 16-bit program built with -3 actually contains.
	void test_cpu_386()
	{
		machine m;

		{
			// xor ax,ax / je near +3 / mov ax,2222h / mov ax,1111h
			const uint8_t code[] = {0x31, 0xc0, 0x0f, 0x84, 0x03, 0x00, 0xb8, 0x22, 0x22, 0xb8, 0x11, 0x11};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0x1111, "near jcc taken");
		}

		{
			// mov ax,5 / cmp ax,5 / sete bl / setne bh
			const uint8_t code[] = {0xb8, 0x05, 0x00, 0x3d, 0x05, 0x00, 0x0f, 0x94, 0xc3, 0x0f, 0x95, 0xc7};
			load_code(m, code, sizeof(code));
			step(m, 4);
			check_equal(m.state().cpu.bl(), 1, "sete");
			check_equal(m.state().cpu.bh(), 0, "setne");
		}

		{
			// mov bl,0FFh / movzx ax,bl / movsx cx,bl
			const uint8_t code[] = {0xb3, 0xff, 0x0f, 0xb6, 0xc3, 0x0f, 0xbe, 0xcb};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0x00ff, "movzx zero extends");
			check_equal(m.state().cpu.cx(), 0xffff, "movsx sign extends");
		}

		{
			// mov ax,0 / bts ax,5 / bt ax,5
			const uint8_t code[] = {0xb8, 0x00, 0x00, 0x0f, 0xba, 0xe8, 0x05, 0x0f, 0xba, 0xe0, 0x05};
			load_code(m, code, sizeof(code));
			step(m, 2);
			check_equal(m.state().cpu.ax(), 0x0020, "bts sets the bit");
			check(!m.state().cpu.cf(), "bts reports the old bit");
			step(m, 1);
			check(m.state().cpu.cf(), "bt reads the bit back");
		}

		{
			// mov ax,0100h / bsf bx,ax / bsr cx,ax
			const uint8_t code[] = {0xb8, 0x00, 0x01, 0x0f, 0xbc, 0xd8, 0x0f, 0xbd, 0xc8};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.bx(), 8, "bsf finds the low bit");
			check_equal(m.state().cpu.cx(), 8, "bsr finds the high bit");
		}

		{
			// mov ax,1234h / mov bx,5678h / shld ax,bx,4
			const uint8_t code[] = {0xb8, 0x34, 0x12, 0xbb, 0x78, 0x56, 0x0f, 0xa4, 0xd8, 0x04};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0x2345, "shld");
		}

		{
			// mov ax,1234h / mov bx,5678h / shrd ax,bx,4
			const uint8_t code[] = {0xb8, 0x34, 0x12, 0xbb, 0x78, 0x56, 0x0f, 0xac, 0xd8, 0x04};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0x8123, "shrd");
		}

		{
			// mov ax,5 / mov bx,-3 / imul ax,bx
			const uint8_t code[] = {0xb8, 0x05, 0x00, 0xbb, 0xfd, 0xff, 0x0f, 0xaf, 0xc3};
			load_code(m, code, sizeof(code));
			step(m, 3);
			check_equal(m.state().cpu.ax(), 0xfff1, "imul r16,rm16");
		}

		{
			// mov si,2000h / lfs bx,[si], then read through the fs override
			machine_state& s = m.state();
			const uint8_t code[] = {0xbe, 0x00, 0x20, 0x0f, 0xb4, 0x1c, 0x64, 0xa0, 0x10, 0x00};
			load_code(m, code, sizeof(code));
			s.memory[0x22000] = 0x34;
			s.memory[0x22001] = 0x12;
			s.memory[0x22002] = 0x00;
			s.memory[0x22003] = 0x30;
			s.memory[0x30010] = 0x5a;
			step(m, 4); // the fs prefix is a step of its own
			check_equal(s.cpu.bx(), 0x1234, "lfs offset");
			check_equal(s.cpu.fs(), 0x3000, "lfs segment");
			check_equal(s.cpu.al(), 0x5a, "fs segment override");
		}

		{
			// mov ax,4321h / mov fs,ax / push fs / pop gs
			const uint8_t code[] = {0xb8, 0x21, 0x43, 0x8e, 0xe0, 0x0f, 0xa0, 0x0f, 0xa9};
			load_code(m, code, sizeof(code));
			step(m, 4);
			check_equal(m.state().cpu.fs(), 0x4321, "mov fs,ax");
			check_equal(m.state().cpu.gs(), 0x4321, "push fs / pop gs");
		}
	}

	void test_interrupts()
	{
		machine m;
		machine_state& s = m.state();

		// int 10h ah=0Fh reports the mode the BIOS set at reset.
		const uint8_t code[] = {0xb4, 0x0f, 0xcd, 0x10};
		load_code(m, code, sizeof(code));
		for (int i = 0; i < 8; ++i) cpu_step(s);
		check_equal(s.cpu.al(), 3, "int 10h reports mode 3");
		check_equal(s.cpu.ah(), 80, "int 10h reports 80 columns");

		// A program can take a vector over and see its own handler run.
		mem_write16(s, 0x21 * 4, 0x0000);
		mem_write16(s, 0x21 * 4 + 2, 0x4000);
		s.memory[0x40000] = 0xb8; // mov ax,0BEEFh
		s.memory[0x40001] = 0xef;
		s.memory[0x40002] = 0xbe;
		s.memory[0x40003] = 0xcf; // iret
		const uint8_t hook[] = {0xcd, 0x21};
		load_code(m, hook, sizeof(hook));
		for (int i = 0; i < 3; ++i) cpu_step(s);
		check_equal(s.cpu.ax(), 0xbeef, "a hooked vector runs the program's handler");
	}

	void test_timer()
	{
		machine m;
		machine_state& s = m.state();

		// Program channel 0 for a fast tick and check IRQ 0 arrives.
		io_write8(s, 0x43, 0x36);
		io_write8(s, 0x40, 0xe8);
		io_write8(s, 0x40, 0x03); // 1000 ticks
		pit_step(s, s.cpu_hz / 1000);
		check((s.pic.master.irr & 0x01) != 0, "timer raises IRQ 0");

		const uint32_t before = mem_read16(s, 0x46c);
		s.cpu.flags |= flag_if;
		for (int i = 0; i < 64; ++i) cpu_step(s);
		check(mem_read16(s, 0x46c) != before, "the BIOS tick count advances");
	}

	void test_video()
	{
		machine m;
		machine_state& s = m.state();

		vga_set_mode(s, 0x13);
		check_equal(uint32_t(s.vga.width), 320, "mode 13h width");
		check_equal(uint32_t(s.vga.height), 200, "mode 13h height");
		mem_write8(s, 0xa0000 + 100, 42);
		check_equal(mem_read8(s, 0xa0000 + 100), 42, "mode 13h memory is linear");
		s.vga.dac[42][0] = 63;
		s.vga.dac[42][1] = 0;
		s.vga.dac[42][2] = 0;
		vga_render(s);
		check_equal(s.vga.framebuffer[100], 0xff0000, "mode 13h renders through the DAC");

		vga_set_mode(s, 0x12);
		check_equal(uint32_t(s.vga.width), 640, "mode 12h width");
		// Write a pixel through the planar path: map mask 0x0F, bit mask 0x80.
		io_write8(s, 0x3c4, 0x02);
		io_write8(s, 0x3c5, 0x0f);
		io_write8(s, 0x3ce, 0x08);
		io_write8(s, 0x3cf, 0x80);
		io_write8(s, 0x3ce, 0x00);
		io_write8(s, 0x3cf, 0x0f);
		io_write8(s, 0x3ce, 0x01);
		io_write8(s, 0x3cf, 0x0f);
		mem_read8(s, 0xa0000); // load the latches
		mem_write8(s, 0xa0000, 0xff);
		check_equal(vga_get_pixel(s, 0, 0), 15, "planar set/reset writes all four planes");
		check_equal(vga_get_pixel(s, 1, 0), 0, "the bit mask limits the write to one pixel");

		vga_set_mode(s, 0x03);
		vga_write_char(s, 0, 'A', 0x07, true);
		check_equal(s.vga.mem[0], 'A', "text mode writes plane 0");
		check_equal(s.vga.mem[1], 0x07, "text mode writes plane 1");
		check_equal(s.vga.cursor_x[0], 1, "the cursor advances");

		// CRTC register 0Ah bit 5 controls cursor visibility, and vga_reset
		// clears dirty registers while preserving render_enabled.
		io_write8(s, 0x3d4, 0x0a);
		io_write8(s, 0x3d5, 0x26);
		check(!s.vga.cursor_visible && s.vga.cursor_start == 6, "CRTC 0Ah bit 5 hides the cursor");
		io_write8(s, 0x3d5, 0x06);
		check(s.vga.cursor_visible, "CRTC 0Ah bit 5 clear shows the cursor");
		s.vga.attr_flipflop = true;
		s.vga.cga_color_select = 0x3f;
		s.vga.render_enabled = false;
		vga_reset(s.vga);
		check(!s.vga.attr_flipflop && s.vga.cga_color_select == 0 && !s.vga.render_enabled,
		      "vga_reset clears register state while preserving render_enabled");
	}

	void test_dos_memory()
	{
		machine m;
		machine_state& s = m.state();

		uint16_t largest = 0;
		const uint16_t first = dos_alloc(s, 0x100, largest);
		const uint16_t second = dos_alloc(s, 0x100, largest);
		check(first != 0 && second != 0, "two blocks allocate");
		check(second > first + 0x100, "blocks do not overlap");
		check(dos_free(s, first), "a block frees");
		const uint16_t again = dos_alloc(s, 0x80, largest);
		check_equal(again, first, "a freed block is reused");
		check(dos_resize(s, second, 0x40, largest), "a block shrinks");

		char resolved[128] = {};
		dos_resolve_path(s, "GAME.EXE", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\GAME.EXE") == 0, "a bare name resolves against the root");
		dos_resolve_path(s, "sub\\..\\data\\file.dat", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\DATA\\FILE.DAT") == 0, "\"..\" collapses");
		dos_resolve_path(s, "A:\\X\\Y.Z", resolved, sizeof(resolved));
		check(strcmp(resolved, "A:\\X\\Y.Z") == 0, "an explicit drive is kept");

		// What CD and INT 21h AH=3Bh leave behind once a program is not at the root.
		snprintf(s.dos.cwd[2], sizeof(s.dos.cwd[2]), "%s", "\\GAMES");
		dos_resolve_path(s, "wl.exe", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\GAMES\\WL.EXE") == 0, "a bare name resolves against the current directory");
		dos_resolve_path(s, "*.*", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\GAMES\\*.*") == 0, "a wildcard resolves against the current directory");
		dos_resolve_path(s, "..", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\") == 0, "\"..\" leaves the current directory");
		dos_resolve_path(s, "\\X.DAT", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\X.DAT") == 0, "a rooted path ignores the current directory");
		snprintf(s.dos.cwd[2], sizeof(s.dos.cwd[2]), "%s", "\\");
		dos_resolve_path(s, "GAME.EXE", resolved, sizeof(resolved));
		check(strcmp(resolved, "C:\\GAME.EXE") == 0, "CD \\ leaves the root as the current directory");
		dos_resolve_path(s, "1:FOO.TXT", resolved, sizeof(resolved));
		check(strcmp(resolved, "1:\\FOO.TXT") == 0, "a non-letter drive prefix does not index cwd out of bounds");
		s.dos.cwd[2][0] = 0;

		// A corrupted self-referencing MCB cannot hang dos_alloc.
		machine corrupt;
		write8(corrupt.state(), corrupt.state().dos.first_mcb, 0, 'M');
		write16(corrupt.state(), corrupt.state().dos.first_mcb, 1, 0x0008);
		write16(corrupt.state(), corrupt.state().dos.first_mcb, 3, 0xffff);
		check(dos_alloc(corrupt.state(), 0x10, largest) == 0, "a corrupted MCB loop terminates dos_alloc");
	}

	void test_loader()
	{
		machine m;

		// A minimal MZ with one relocation, so a correct load can be seen in
		// the segment value the program reads back.
		uint8_t image[64] = {};
		const auto set_word = [&](int offset, uint16_t value)
		{
			image[offset] = uint8_t(value);
			image[offset + 1] = uint8_t(value >> 8);
		};
		image[0] = 'M';
		image[1] = 'Z';
		set_word(0x02, 39);   // bytes in last block
		set_word(0x04, 1);    // blocks
		set_word(0x06, 1);    // relocations
		set_word(0x08, 2);    // header paragraphs
		set_word(0x0a, 0x10); // minimum extra paragraphs
		set_word(0x0c, 0xffff);
		set_word(0x0e, 0x0000); // ss
		set_word(0x10, 0x0100); // sp
		set_word(0x14, 0x0000); // ip
		set_word(0x16, 0x0000); // cs
		set_word(0x18, 0x001c); // relocation table
		set_word(0x1c, 0x0001); // relocation offset
		set_word(0x1e, 0x0000); // relocation segment
		image[0x20] = 0xb8;     // mov ax,0000 (relocated)
		image[0x23] = 0xb4;     // mov ah,4Ch
		image[0x24] = 0x4c;
		image[0x25] = 0xcd; // int 21h
		image[0x26] = 0x21;

		check(m.load_program(image, 39, "C:\\TEST.EXE", ""), "the MZ image loads");
		machine_state& s = m.state();
		const uint16_t load_segment = s.dos.image_segment;
		check_equal(s.cpu.cs(), load_segment, "CS points at the loaded image");
		check_equal(s.cpu.ds(), s.dos.psp_segment, "DS points at the PSP");
		check_equal(read8(s, s.dos.psp_segment, 0), 0xcd, "the PSP starts with INT 20h");
		cpu_step(s);
		check_equal(s.cpu.ax(), load_segment, "the relocation was applied");

		// The COM path: load at PSP:0100 with all four segments equal.
		const uint8_t com[] = {0xb8, 0x21, 0x43, 0xcd, 0x20};
		check(m.load_program(com, sizeof(com), "C:\\TEST.COM", ""), "the COM image loads");
		check_equal(m.state().cpu.ip, 0x100, "a COM starts at 0100");
		check_equal(m.state().cpu.cs(), m.state().cpu.ds(), "a COM has CS = DS");

		// An MZ header whose min_alloc overflows 16-bit paragraphs is rejected cleanly.
		uint8_t huge_mz[64] = {};
		huge_mz[0] = 'M';
		huge_mz[1] = 'Z';
		huge_mz[0x02] = 64;
		huge_mz[0x04] = 1;
		huge_mz[0x08] = 2;
		huge_mz[0x0a] = 0xff;
		huge_mz[0x0b] = 0xff;
		check(!m.load_program(huge_mz, sizeof(huge_mz), "C:\\HUGE.EXE", ""),
		      "an MZ header overflowing 16-bit paragraphs is refused");
	}

	void test_program_run()
	{
		machine m;

		// mov ah,9 / mov dx,010Ch / int 21h / mov ax,4C00h / int 21h / "HELLO$"
		// clang-format off
		const uint8_t com[] = {
			0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
			'H', 'E', 'L', 'L', 'O', '$'
		};
		// clang-format on
		check(m.load_program(com, sizeof(com), "C:\\HELLO.COM", ""), "the test program loads");
		m.exec(200000);
		check(m.exited(), "the program terminated");
		check_equal(m.exit_code(), 0, "the exit code is zero");

		char screen[4096] = {};
		m.text_screen(screen, sizeof(screen));
		check(strstr(screen, "HELLO") != nullptr, "INT 21h AH=09 reached the screen");
	}

	// INT 21h AH=0Ah spans one call per key. A second read into the same buffer
	// starts empty rather than after the first, and Enter echoes only the
	// carriage return, as DOS does.
	void test_line_input()
	{
		// Reads a line into the buffer at 0123h twice, then writes the second with AH=40h.
		// clang-format off
		std::vector<uint8_t> com = {
			0xba, 0x23, 0x01, 0xb4, 0x0a, 0xcd, 0x21, 0xba, 0x23, 0x01, 0xb4, 0x0a, 0xcd, 0x21,
			0xb4, 0x40, 0xbb, 0x01, 0x00, 0x8a, 0x0e, 0x24, 0x01, 0xb5, 0x00, 0xba, 0x25, 0x01,
			0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
		};
		// clang-format on
		com.push_back(20); // capacity; the count and the text follow
		com.resize(com.size() + 22, 0);

		machine m;
		check(m.load_program(com.data(), uint32_t(com.size()), "C:\\READ.COM", ""), "the line input program loads");
		const machine_key typed[] = {
			machine_key::a, machine_key::b, machine_key::c,     machine_key::enter,
			machine_key::x, machine_key::y, machine_key::enter,
		};
		for (const machine_key key : typed)
		{
			m.key_down(key);
			m.key_up(key);
			for (int frame = 0; frame < 2; ++frame) m.exec(m.cycles_per_frame());
		}
		for (int frame = 0; frame < 10 && !m.exited(); ++frame) m.exec(m.cycles_per_frame());
		check(m.exited(), "both lines were read");

		char screen[4096] = {};
		m.text_screen(screen, sizeof(screen));
		check(strncmp(screen, "xyc", 3) == 0, "Enter echoes a carriage return and no line feed");
		check(strstr(screen, "abcxy") == nullptr, "a second read into the same buffer starts empty");
	}

	// DOS's character input hands over an extended key in two calls: 0, then
	// the scancode. A C program's getch() reads arrows and F-keys that way.
	void test_console_keys()
	{
		// Three reads with AH=08h, stored at 0200h, 0201h and 0202h.
		// clang-format off
		const uint8_t com[] = {
			0xb4, 0x08, 0xcd, 0x21, 0xa2, 0x00, 0x02,
			0xb4, 0x08, 0xcd, 0x21, 0xa2, 0x01, 0x02,
			0xb4, 0x08, 0xcd, 0x21, 0xa2, 0x02, 0x02,
			0xb8, 0x00, 0x4c, 0xcd, 0x21,
		};
		// clang-format on
		machine m;
		check(m.load_program(com, sizeof(com), "C:\\GETCH.COM", ""), "the getch program loads");
		const uint16_t psp = m.state().dos.psp_segment;
		for (const machine_key key : {machine_key::f1, machine_key::a})
		{
			m.key_down(key);
			m.key_up(key);
			for (int frame = 0; frame < 2; ++frame) m.exec(m.cycles_per_frame());
		}
		for (int frame = 0; frame < 4 && !m.exited(); ++frame) m.exec(m.cycles_per_frame());
		check(m.exited(), "two keys answer three reads");
		check_equal(read8(m.state(), psp, 0x200), 0x00, "an extended key reads as 0 first");
		check_equal(read8(m.state(), psp, 0x201), 0x3b, "then as its scancode");
		check_equal(read8(m.state(), psp, 0x202), 'a', "and the next key follows it");
	}

	void test_sound()
	{
		machine m;
		machine_state& s = m.state();
		m.set_audio_enabled(true);

		// The AdLib detection sequence: start timer 1 and read the status.
		io_write8(s, 0x388, 0x04);
		io_write8(s, 0x389, 0x60);
		io_write8(s, 0x388, 0x04);
		io_write8(s, 0x389, 0x21);
		check_equal(io_read8(s, 0x388), 0xc0, "an AdLib answers the detection sequence");

		// A note through channel 0 has to produce something audible.
		// clang-format off
		const uint8_t writes[][2] = {
			{0x20, 0x01}, {0x23, 0x01}, {0x40, 0x10}, {0x43, 0x00},
			{0x60, 0xf0}, {0x63, 0xf0}, {0x80, 0x77}, {0x83, 0x77},
			{0xa0, 0x98}, {0xb0, 0x31}, {0xc0, 0x01},
		};
		// clang-format on
		for (const auto& write : writes)
		{
			io_write8(s, 0x388, write[0]);
			io_write8(s, 0x389, write[1]);
		}
		s.cycles += 100000;

		int16_t samples[735] = {};
		m.generate_audio(samples, 735);
		int peak = 0;
		for (const int16_t sample : samples) peak = sample > peak ? sample : peak;
		check(peak > 200, "the OPL produces output after a key-on");

		// The speaker gate has to be audible too.
		io_write8(s, 0x43, 0xb6);
		io_write8(s, 0x42, 0x00);
		io_write8(s, 0x42, 0x10);
		io_write8(s, 0x61, 0x03);
		s.cycles += 100000;
		m.generate_audio(samples, 735);
		peak = 0;
		for (const int16_t sample : samples) peak = sample > peak ? sample : peak;
		check(peak > 200, "the PC speaker produces output when gated on");

		// Audio is the host's setting: starting a program must not silence it.
		machine_reset(s);
		check(s.sound.enabled, "a reset keeps audio enabled");
		io_write8(s, 0x43, 0xb6);
		io_write8(s, 0x42, 0x00);
		io_write8(s, 0x42, 0x10);
		io_write8(s, 0x61, 0x03);
		s.cycles += 100000;
		m.generate_audio(samples, 735);
		peak = 0;
		for (const int16_t sample : samples) peak = sample > peak ? sample : peak;
		check(peak > 200, "the speaker still sounds after a reset");
	}

	void test_shell()
	{
		machine m;
		m.start_shell();
		check(m.shell_active(), "the shell comes up");

		const auto type = [&](const char* text)
		{
			for (const char* p = text; *p != 0; ++p) bios_push_key(m.state(), 0, uint8_t(*p));
			m.exec(m.cycles_per_frame());
		};

		char screen[8192] = {};
		type("ver\r");
		m.text_screen(screen, sizeof(screen));
		check(strstr(screen, "DOS 5.00") != nullptr, "a built-in command runs");

		type("nosuchthing\r");
		m.text_screen(screen, sizeof(screen));
		check(strstr(screen, "Bad command") != nullptr, "an unknown command is reported");
		check(strstr(screen, "C:\\>") != nullptr, "the prompt comes back");

		// Backspace has to edit the line rather than reach the command.
		type("verx\b\r");
		m.text_screen(screen, sizeof(screen));
		int versions = 0;
		for (const char* p = screen; (p = strstr(p, "DOS 5.00")) != nullptr; ++p) ++versions;
		check(versions == 2, "backspace edits the line before it is run");
	}

	// A host that serves one file from memory, so the EXEC path can be tested
	// without anything on disk.
	class memory_host final : public host_services
	{
	public:
		void add(const char* path, const std::vector<uint8_t>& contents)
		{
			name_ = path;
			contents_ = contents;
		}

		int file_open(const char* path, int) override
		{
			if (name_ != path) return -1;
			position_ = 0;
			return 7;
		}

		int file_create(const char*, uint8_t) override { return -1; }
		void file_close(int) override {}

		int file_read(int, uint8_t* buffer, int length) override
		{
			int copied = 0;
			while (copied < length && position_ < contents_.size()) buffer[copied++] = contents_[position_++];
			return copied;
		}

		int file_write(int, const uint8_t*, int) override { return -1; }
		int32_t file_seek(int, int32_t, int) override { return -1; }
		bool file_delete(const char*) override { return false; }
		bool file_rename(const char*, const char*) override { return false; }

		bool file_info(const char* path, host_file_info& info) override
		{
			if (name_ != path) return false;
			info.size = uint32_t(contents_.size());
			return true;
		}

		bool file_set_attributes(const char*, uint8_t) override { return false; }
		int find_first(const char*, uint8_t, host_file_info&) override { return -1; }
		bool find_next(int, host_file_info&) override { return false; }
		void find_close(int) override {}
		bool make_directory(const char*) override { return false; }
		bool remove_directory(const char*) override { return false; }
		bool directory_exists(const char*) override { return false; }
		uint32_t free_space() override { return 0x100000; }

		void clock(int& year, int& month, int& day, int& weekday, int& hour, int& minute, int& second,
		           int& hundredths) override
		{
			year = 1990;
			month = 1;
			day = 1;
			weekday = 1;
			hour = 12;
			minute = 0;
			second = 0;
			hundredths = 0;
		}

	private:
		std::string name_;
		std::vector<uint8_t> contents_;
		size_t position_ = 0;
	};

	// A program started from the prompt, and one that will not load.
	void test_shell_programs()
	{
		const auto run_from_prompt = [](memory_host& host, const char* typed, char* screen, int screen_size)
		{
			machine m;
			m.set_host(&host);
			m.start_shell();
			for (const char* p = typed; *p != 0; ++p) bios_push_key(m.state(), 0, uint8_t(*p));
			for (int frame = 0; frame < 30; ++frame) m.exec(m.cycles_per_frame());
			m.text_screen(screen, screen_size);
			return m.shell_active() && !m.state().shell.program_running;
		};

		char screen[8192] = {};
		{
			// mov ah,9 / mov dx,010Ch / int 21h / mov ax,4C05h / int 21h / "HELLO$"
			memory_host host;
			// clang-format off
			host.add("C:\\HELLO.COM", {0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x05, 0x4c, 0xcd, 0x21,
			                           'H', 'E', 'L', 'L', 'O', '$'});
			// clang-format on
			check(run_from_prompt(host, "hello\r", screen, sizeof(screen)),
			      "a program run from the prompt returns to it");
			check(strstr(screen, "HELLO") != nullptr, "a text program's output is still on screen when it ends");
			check(strstr(screen, "exit code 5") != nullptr, "the exit code is reported");
		}
		{
			// A .COM is given every free paragraph and this one keeps them all;
			// once it ends, the prompt - and MEM - has them back.
			memory_host host;
			// clang-format off
			host.add("C:\\HELLO.COM", {0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x05, 0x4c, 0xcd, 0x21,
			                           'H', 'E', 'L', 'L', 'O', '$'});
			// clang-format on
			machine m;
			m.set_host(&host);
			m.start_shell();
			uint16_t before = 0, after = 0;
			dos_alloc(m.state(), 0xffff, before);
			for (const char* p = "hello\r"; *p != 0; ++p) bios_push_key(m.state(), 0, uint8_t(*p));
			for (int frame = 0; frame < 30; ++frame) m.exec(m.cycles_per_frame());
			dos_alloc(m.state(), 0xffff, after);
			check(m.exit_code() == 5 && before > 0 && after == before, "a program's memory is free again once it ends");
		}
		{
			memory_host host;
			host.add("C:\\TINY.COM", {0x90});
			check(run_from_prompt(host, "tiny\r", screen, sizeof(screen)),
			      "a program that will not load leaves the prompt");
			check(strstr(screen, "too small") != nullptr, "the reason it would not load is shown");
			check(strstr(screen, "C:\\>C:\\>") == nullptr, "the prompt is shown once");
			check(strstr(screen, "Type HELP") == nullptr, "the banner is not shown again");
		}
		{
			// Writes its own command tail to stdout: mov ah,40h / mov bx,1 /
			// mov cl,[0080h] / mov ch,0 / mov dx,0081h / int 21h / mov ax,4C00h / int 21h
			memory_host host;
			host.add("C:\\ARGS.COM", {0xb4, 0x40, 0xbb, 0x01, 0x00, 0x8a, 0x0e, 0x80, 0x00, 0xb5, 0x00,
			                          0xba, 0x81, 0x00, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21});
			run_from_prompt(host, "args one two\r", screen, sizeof(screen));
			check(strstr(screen, "one two") != nullptr, "a program run from the prompt gets its command line");
		}
	}

	// One program held in memory, for the compiler tests: ddc asks for it by
	// its name and finds nothing else, so a test includes nothing.
	struct text_source
	{
		DdcSources base; // first, so the callback can cast its way back here
		const char* name;
		const char* text;
	};

	int load_text(DdcSources* self, const char* path, const void** bytes, size_t* size)
	{
		const text_source* source = reinterpret_cast<const text_source*>(self);
		if (strcmp(path, source->name) != 0) return 0;
		*bytes = source->text;
		*size = strlen(source->text);
		return 1;
	}

	// Every compiler test runs at each CPU level, so the 386 encodings are
	// covered by the same answers rather than by a separate set of checks.
	DdcCpu compiling_for = DDC_CPU_8086;

	struct compiled
	{
		bool ok = false;
		std::vector<uint8_t> image;
		std::vector<std::string> functions; // the ones kept, in address order
		std::string diagnostics;            // as ddc prints them
		std::string json;                   // the same with each one's code
	};

	compiled compile_source(const char* source, const char* name, int optimisation = 2,
	                        DdcDosFormat format = DDC_DOS_COM)
	{
		text_source sources = {{load_text}, name, source};
		DdcDosOptions options;
		ddc_dos_options_init(&options);
		options.cpu = compiling_for;
		options.format = format;
		options.optimisation = optimisation;
		DdcDosResult result;
		compiled out;
		out.ok = ddc_dos_compile(&name, 1, &sources.base, &options, &result) != 0;
		if (out.ok) out.image.assign(result.image, result.image + result.image_size);
		for (int i = 0; i < result.function_count; ++i) out.functions.emplace_back(result.functions[i].name);
		out.diagnostics = result.diagnostics != nullptr ? result.diagnostics : "";
		out.json = result.diagnostics_json != nullptr ? result.diagnostics_json : "";
		ddc_dos_result_free(&result);
		return out;
	}

	bool compile_text(const char* source, std::vector<uint8_t>& image, const char* name, int optimisation = 2)
	{
		compiled result = compile_source(source, name, optimisation);
		if (!result.ok) printf("%s", result.diagnostics.c_str());
		image = std::move(result.image);
		return result.ok;
	}

	// Runs a compiled program as C:\TEST.COM on the processor it was compiled
	// for - the 8086's code on the strict 8086, which stops at anything an 8088
	// does not have - and gives back the text screen and the exit code.
	std::string run_image(const std::vector<uint8_t>& image, host_services* host, int* exit_code = nullptr)
	{
		machine m;
		m.set_cpu_model(compiling_for == DDC_CPU_386 ? cpu_model::i386 : cpu_model::i8086_strict);
		if (host != nullptr) m.set_host(host);
		if (exit_code != nullptr) *exit_code = -1;
		if (!m.load_program(image.data(), uint32_t(image.size()), "C:\\TEST.COM", "")) return "";
		for (int frame = 0; frame < 400 && !m.exited(); ++frame) m.exec(m.cycles_per_frame());
		if (exit_code != nullptr && m.exited()) *exit_code = int(m.exit_code());
		char screen[8192] = {};
		m.text_screen(screen, sizeof(screen));
		return screen;
	}

	void test_compiler()
	{
		std::vector<uint8_t> image;

		// Expressions, control flow, recursion, pointers and the preprocessor.
		const char* arithmetic =
			"int __int21(int ax, int bx, int cx, int dx);\n"
			"#define OUT(c) __int21(0x0200, 0, 0, (c))\n"
			"void putch(int c) { OUT(c); }\n"
			"void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }\n"
			"void putu(unsigned v) {\n"
			"  char d[8]; int at;\n"
			"  if (v == 0) { putch('0'); return; }\n"
			"  at = 0;\n"
			"  while (v) { d[at] = (char)('0' + v % 10); v = v / 10; at = at + 1; }\n"
			"  while (at > 0) { at = at - 1; putch(d[at]); }\n"
			"}\n"
			"int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }\n"
			"struct point { int x; int y; };\n"
			"struct point origin;\n"
			"int total(int *values, int count) {\n"
			"  int sum; int i; sum = 0;\n"
			"  for (i = 0; i < count; i = i + 1) sum = sum + values[i];\n"
			"  return sum;\n"
			"}\n"
			"int main(void) {\n"
			"  int numbers[4]; int i;\n"
			"  puts(\"A\"); putu(fib(10));\n"
			"  puts(\"B\"); putu(1000 / 8 + 3 * 4);\n"
			"  origin.x = 20; origin.y = 22;\n"
			"  puts(\"C\"); putu(origin.x + origin.y);\n"
			"  for (i = 0; i < 4; i = i + 1) numbers[i] = (i + 1) * 10;\n"
			"  puts(\"D\"); putu(total(numbers, 4));\n"
			"  puts(\"E\");\n"
			"  switch (numbers[1]) { case 10: putu(1); break; case 20: putu(2); break; default: putu(9); }\n"
			"#ifdef __DOS__\n"
			"  puts(\"F\");\n"
			"#endif\n"
			"  return 0;\n"
			"}\n";

		check(compile_text(arithmetic, image, "arithmetic.c"), "the compiler accepts the test program");
		if (!image.empty())
		{
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("A55"), "recursion and unsigned printing work");
			check(screen.contains("B137"), "operator precedence is right");
			check(screen.contains("C42"), "structure members work");
			check(screen.contains("D100"), "arrays and pointer parameters work");
			check(screen.contains("E2"), "switch picks the right case");
			check(screen.contains('F'), "the preprocessor defines __DOS__");
		}

		// 32-bit arithmetic, which an 8086 has no instruction for: everything
		// harder than an add goes through a helper the compiler emits.
		const char* wide = "int __int21(int ax, int bx, int cx, int dx);\n"
						   "void putch(int c) { __int21(0x0200, 0, 0, c); }\n"
						   "void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }\n"
						   "void putl(long v) {\n"
						   "  char d[12]; int at;\n"
						   "  if (v < 0) { putch('-'); v = -v; }\n"
						   "  if (v == 0) { putch('0'); return; }\n"
						   "  at = 0;\n"
						   "  while (v != 0) { d[at] = (char)('0' + (int)(v % 10)); v = v / 10; at = at + 1; }\n"
						   "  while (at > 0) { at = at - 1; putch(d[at]); }\n"
						   "}\n"
						   "long total;\n"
						   "int main(void) {\n"
						   "  long a; long b; unsigned long u; int i;\n"
						   "  a = 100000; b = 7;\n"
						   "  puts(\"A\"); putl(a * b);\n"
						   "  puts(\"B\"); putl(a / b);\n"
						   "  puts(\"C\"); putl(a % b);\n"
						   "  puts(\"D\"); putl(-a / b);\n"
						   "  puts(\"E\"); putl(1L << 20);\n"
						   "  puts(\"F\"); putl(a > 99999 ? 1 : 0);\n"
						   "  u = 2000000; u = u * 2000;\n"
						   "  puts(\"G\"); putl((long)(u / 1000));\n"
						   "  total = 0;\n"
						   "  for (i = 0; i < 5; i = i + 1) total = total + 1000000;\n"
						   "  puts(\"H\"); putl(total);\n"
						   "  puts(\"I\"); putl((long)sizeof(long));\n"
						   "  return 0;\n"
						   "}\n";

		check(compile_text(wide, image, "wide.c"), "the compiler accepts 32-bit arithmetic");
		if (!image.empty())
		{
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("A700000"), "a 32-bit multiply is right");
			check(screen.contains("B14285"), "a signed 32-bit divide is right");
			check(screen.contains("C5"), "a 32-bit remainder is right");
			check(screen.contains("D-14285"), "a negative divide truncates towards zero");
			check(screen.contains("E1048576"), "a 32-bit shift is right");
			check(screen.contains("F1"), "a 32-bit comparison is right");
			check(screen.contains("G4000000"), "an unsigned 32-bit divide is right");
			check(screen.contains("H5000000"), "a 32-bit global accumulates");
			check(screen.contains("I4"), "long is four bytes");
		}

		// The shapes the code generator has special cases for: an operand that
		// can be placed rather than pushed, a comparison left in the flags, a
		// dereference whose address stays in memory, a statement applied
		// straight to a variable, and a loop with its condition at the bottom.
		const char* placement = "int __int21(int ax, int bx, int cx, int dx);\n"
								"void putch(int c) { __int21(0x0200, 0, 0, c); }\n"
								"void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }\n"
								"void putu(unsigned v) {\n"
								"  char d[8]; int at;\n"
								"  if (v == 0) { putch('0'); return; }\n"
								"  at = 0;\n"
								"  while (v) { d[at] = (char)('0' + v % 10); v = v / 10; at = at + 1; }\n"
								"  while (at > 0) { at = at - 1; putch(d[at]); }\n"
								"}\n"
								"int failed; int counter; int numbers[8]; long total;\n"
								"struct point { int x; int y; long z; };\n"
								"struct point points[4];\n"
								"void expect(int ok, int id) { if (!ok) { failed = 1; puts(\"X\"); putu(id); } }\n"
								"int bump(void) { counter = counter + 1; return counter; }\n"
								"int main(void) {\n"
								"  int i; int j; long a; int *p; struct point *q; unsigned u; char c;\n"
								"  failed = 0;\n"
								"  i = 5; i++; ++i; i--; expect(i == 6, 1);\n"
								"  i += 10; i -= 6; i = i + 3; expect(i == 13, 2);\n"
								"  i &= 12; i |= 1; i ^= 5; expect(i == 8, 3);\n"
								"  j = 4; i = i + j; expect(i == 12, 4);\n"
								"  i = 5; j = i++; expect(j == 5 && i == 6, 5);\n"
								"  j = ++i; expect(j == 7 && i == 7, 6);\n"
								"  total = 100000; total += 100000; a = 7; total = total + a;\n"
								"  expect(total == 200007, 7);\n"
								"  numbers[0] = 11; numbers[1] = 22; numbers[2] = 33;\n"
								"  p = &numbers[0]; p++; expect(*p == 22, 8);\n"
								"  p += 1; expect(*p == 33, 9); p = p - 2; expect(*p == 11, 10);\n"
								"  points[1].x = 4; points[1].y = 5; points[1].z = 400000;\n"
								"  q = &points[1];\n"
								"  expect(q->x == 4 && q->y == 5 && q->z == 400000, 11);\n"
								"  q->y = q->y + 2; q->z += 1;\n"
								"  expect(points[1].y == 7 && points[1].z == 400001, 12);\n"
								"  i = 3; j = 4;\n"
								"  expect((i < j) == 1 && (i > j) == 0 && !(i > j), 13);\n"
								"  expect((i < j) + (j < i) == 1, 14);\n"
								"  u = 40000; expect(u > 100 && !(u < 100), 15);\n"
								"  counter = 0; i = bump() + counter; expect(i == 1 || i == 2, 16);\n"
								"  counter = 0; i = counter + bump(); expect(i == 1 || i == 2, 17);\n"
								"  a = 0x12345678;\n"
								"  expect((a >> 16) == 0x1234 && (a >> 8) == 0x123456, 18);\n"
								"  expect((a << 4) == 0x23456780 && (a & 0xffff) == 0x5678, 19);\n"
								"  a = -70000;\n"
								"  expect((a >> 16) == -2 && (a >> 1) == -35000, 20);\n"
								"  expect(a * 4 == -280000 && a / 8 == -8750, 21);\n"
								"  i = 100; u = 100;\n"
								"  expect(i * 8 == 800 && i / 4 == 25, 22);\n"
								"  expect(u / 8 == 12 && u % 8 == 4, 23);\n"
								"  expect((i << 3) == 800 && (i >> 2) == 25, 24);\n"
								"  for (i = 0; i < 8; i++) numbers[i] = i * i;\n"
								"  j = 0; for (i = 0; i < 8; i++) j += numbers[i];\n"
								"  expect(j == 140, 25);\n"
								"  i = 0; j = 0; while (i < 8) { j = j + numbers[i]; i++; }\n"
								"  expect(j == 140, 26);\n"
								"  j = 0; i = 0; do { j = j + 1; i++; } while (i < 4);\n"
								"  expect(j == 4, 27);\n"
								"  j = 0;\n"
								"  for (i = 0; i < 20; i++) { if (i == 3) continue; if (i == 6) break; j = j + i; }\n"
								"  expect(j == 12, 28);\n"
								"  c = -3; expect(c < 0 && c + 5 == 2, 29);\n"
								"  numbers[3] = 7; p = &numbers[3];\n"
								"  (*p)++; expect(numbers[3] == 8, 30);\n"
								"  ++(*p); expect(numbers[3] == 9, 31);\n"
								"  *p += 5; expect(numbers[3] == 14, 32);\n"
								"  *p = *p * 2; expect(numbers[3] == 28, 33);\n"
								"  q = &points[2]; q->z = 70000; q->z >>= 1;\n"
								"  expect(points[2].z == 35000, 34);\n"
								"  if (!failed) puts(\"OK\");\n"
								"  return 0;\n"
								"}\n";

		check(compile_text(placement, image, "placement.c"), "the compiler accepts the placement program");
		if (!image.empty())
		{
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("OK"), "the generated code is right where it is clever");
		}

		// Calls, small and large, have to mean the same whatever the optimiser
		// made of them: the same answers unoptimised, at -O2 and at -O3.
		const char* whole_program =
			"int __int21(int ax, int bx, int cx, int dx);\n"
			"void putch(int c) { __int21(0x0200, 0, 0, c); }\n"
			"void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }\n"
			"void putu(unsigned v) {\n"
			"  char d[8]; int at;\n"
			"  if (v == 0) { putch('0'); return; }\n"
			"  at = 0;\n"
			"  while (v) { d[at] = (char)('0' + v % 10); v = v / 10; at = at + 1; }\n"
			"  while (at > 0) { at = at - 1; putch(d[at]); }\n"
			"}\n"
			"int failed; int counter; int numbers[4];\n"
			"void expect(int ok, int id) { if (!ok) { failed = 1; puts(\"X\"); putu(id); } }\n"
			"int scale(int v, int f) { return (v * f) >> 2; }\n"
			"int clamp(int v, int low, int high) {\n"
			"  if (v < low) return low;\n"
			"  if (v > high) return high;\n"
			"  return v;\n"
			"}\n"
			"int consume(int n) { n = n + 1; n = n * 2; return n; }\n"
			"long widen(int v) { return (long)v * 100000; }\n"
			"int bump(void) { counter = counter + 1; return counter; }\n"
			"int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }\n"
			"int never_called(int a) { return a * 12345; }\n"
			"void fill(int *p, int v) { p[0] = v; p[1] = v + 1; }\n"
			"int main(void) {\n"
			"  int i; long l;\n"
			"  failed = 0; counter = 0;\n"
			"  expect(scale(100, 3) == 75, 1);\n"
			"  i = 7; expect(scale(i, 4) == 7, 2);\n"
			"  expect(clamp(5, 0, 10) == 5 && clamp(-1, 0, 10) == 0 && clamp(99, 0, 10) == 10, 3);\n"
			"  i = 4; expect(consume(i) == 10 && i == 4, 4);\n"
			"  l = widen(3); expect(l == 300000, 5);\n"
			"  expect(bump() == 1 && bump() == 2 && counter == 2, 6);\n"
			"  expect(fib(10) == 55, 7);\n"
			"  fill(numbers, 9); expect(numbers[0] == 9 && numbers[1] == 10, 8);\n"
			"  i = 0;\n"
			"  while (i < 3) { i = i + scale(4, 1); }\n"
			"  expect(i == 3, 9);\n"
			"  if (!failed) puts(\"OK\");\n"
			"  return 0;\n"
			"}\n";

		for (const int level : {0, 2, 3})
		{
			check(compile_text(whole_program, image, "calls.c", level), "the compiler accepts the whole-program test");
			if (image.empty()) continue;
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("OK"),
			      level == 0 ? "the calls are right unoptimised" : "the calls are right optimised");
		}

		// A function nothing can reach is left out of the program.
		const compiled kept = compile_source(whole_program, "calls.c");
		const auto has = [&](const char* function)
		{
			return std::ranges::find(kept.functions, function) != kept.functions.end();
		};
		check(kept.ok && has("fib") && !has("never_called"), "an unreachable function is left out");

		// Function pointers, which reach a callee through a frame slot rather
		// than a relative call, and goto.
		const char* indirect = "int __int21(int ax, int bx, int cx, int dx);\n"
							   "void putch(int c) { __int21(0x0200, 0, 0, c); }\n"
							   "void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }\n"
							   "void putu(unsigned v) {\n"
							   "  char d[8]; int at;\n"
							   "  if (v == 0) { putch('0'); return; }\n"
							   "  at = 0;\n"
							   "  while (v) { d[at] = (char)('0' + v % 10); v = v / 10; at = at + 1; }\n"
							   "  while (at > 0) { at = at - 1; putch(d[at]); }\n"
							   "}\n"
							   "int twice(int n) { return n * 2; }\n"
							   "int square(int n) { return n * n; }\n"
							   "typedef int (*op_t)(int);\n"
							   "struct entry { int base; int (*run)(int); };\n"
							   "struct entry list[2];\n"
							   "op_t start[2] = { twice, square };\n"
							   "op_t table[2];\n"
							   "int apply(op_t f, int n) { return f(n); }\n"
							   "int main(void) {\n"
							   "  op_t f; int i; int sum;\n"
							   "  f = twice;\n"
							   "  puts(\"A\"); putu(f(21));\n"
							   "  f = square;\n"
							   "  puts(\"B\"); putu((*f)(7));\n"
							   "  puts(\"C\"); putu(apply(twice, 100));\n"
							   "  table[0] = twice; table[1] = square;\n"
							   "  sum = 0;\n"
							   "  for (i = 0; i < 2; i = i + 1) sum = sum + table[i](5);\n"
							   "  puts(\"D\"); putu(sum);\n"
							   "  list[0].base = 3; list[0].run = twice;\n"
							   "  list[1].base = 4; list[1].run = square;\n"
							   "  sum = 0;\n"
							   "  for (i = 0; i < 2; i = i + 1) sum = sum + list[i].run(list[i].base);\n"
							   "  puts(\"E\"); putu(sum);\n"
							   "  puts(\"F\"); putu(start[1](6));\n"
							   "  i = 0;\n"
							   "again:\n"
							   "  i = i + 1;\n"
							   "  if (i < 4) goto again;\n"
							   "  puts(\"G\"); putu(i);\n"
							   "  return 0;\n"
							   "}\n";

		check(compile_text(indirect, image, "indirect.c"), "the compiler accepts function pointers");
		if (!image.empty())
		{
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("A42"), "a call through a pointer variable works");
			check(screen.contains("B49"), "(*f)(x) and f(x) mean the same thing");
			check(screen.contains("C200"), "a function passed as an argument works");
			check(screen.contains("D35"), "a call through an array element works");
			check(screen.contains("E22"), "a call through a structure member works");
			check(screen.contains("F36"), "a global initialised with a function works");
			check(screen.contains("G4"), "goto jumps to a label");
		}

		// Variadic arguments, which are found by address above the last named
		// parameter rather than being passed in any declared slot.
		const char* variadic = "int __int21(int ax, int bx, int cx, int dx);\n"
							   "typedef char *va_list;\n"
							   "#define va_start(ap, last) ((ap) = __args(last))\n"
							   "#define va_arg(ap, type) (*(type *)(((ap) += sizeof(type)) - sizeof(type)))\n"
							   "void putch(int c) { __int21(0x0200, 0, 0, c); }\n"
							   "void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }\n"
							   "void putl(long v) {\n"
							   "  char d[12]; int at;\n"
							   "  if (v < 0) { putch('-'); v = -v; }\n"
							   "  if (v == 0) { putch('0'); return; }\n"
							   "  at = 0;\n"
							   "  while (v != 0) { d[at] = (char)('0' + (int)(v % 10)); v = v / 10; at = at + 1; }\n"
							   "  while (at > 0) { at = at - 1; putch(d[at]); }\n"
							   "}\n"
							   "int total(int count, ...) {\n"
							   "  va_list ap; int i; int sum;\n"
							   "  va_start(ap, count);\n"
							   "  sum = 0;\n"
							   "  for (i = 0; i < count; i = i + 1) sum = sum + va_arg(ap, int);\n"
							   "  return sum;\n"
							   "}\n"
							   "void show(char *label, ...) {\n"
							   "  va_list ap;\n"
							   "  va_start(ap, label);\n"
							   "  puts(label);\n"
							   "  putl(va_arg(ap, long));\n"
							   "  putch(va_arg(ap, int));\n"
							   "}\n"
							   "int main(void) {\n"
							   "  puts(\"A\"); putl((long)total(4, 10, 20, 30, 40));\n"
							   "  puts(\"B\"); putl((long)total(1, 7));\n"
							   "  show(\"C\", 100000L * 7, 'z');\n"
							   "  return 0;\n"
							   "}\n";

		check(compile_text(variadic, image, "variadic.c"), "the compiler accepts variadic functions");
		if (!image.empty())
		{
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("A100"), "variadic arguments are summed in order");
			check(screen.contains("B7"), "a single variadic argument works");
			check(screen.contains("C700000z"), "a 32-bit variadic argument takes two slots");
		}

		// Loading a child through INT 21h AH=4Bh and coming back.
		const char* child = "int __int21(int ax, int bx, int cx, int dx);\n"
							"int main(void) { __int21(0x0200, 0, 0, 'X'); return 0; }\n";
		std::vector<uint8_t> child_image;
		check(compile_text(child, child_image, "child.c"), "the child program compiles");

		const char* parent = "int __int21(int ax, int bx, int cx, int dx);\n"
							 "unsigned __seg(void);\n"
							 "extern int __cf;\n"
							 "char name[16];\n"
							 "unsigned block[7];\n"
							 "char tail[4];\n"
							 "int main(void) {\n"
							 "  name[0] = 'C'; name[1] = ':'; name[2] = 92; name[3] = 'K';\n"
							 "  name[4] = 'I'; name[5] = 'D'; name[6] = '.'; name[7] = 'C';\n"
							 "  name[8] = 'O'; name[9] = 'M'; name[10] = 0;\n"
							 "  tail[0] = 0; tail[1] = 13;\n"
							 "  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();\n"
							 "  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();\n"
							 "  __int21(0x0200, 0, 0, 'P');\n"
							 "  __int21(0x4b00, (int)block, 0, (int)name);\n"
							 "  __int21(0x0200, 0, 0, __cf == 0 ? 'Q' : '!');\n"
							 "  return 0;\n"
							 "}\n";
		check(compile_text(parent, image, "parent.c"), "the parent program compiles");

		if (!image.empty() && !child_image.empty())
		{
			memory_host host;
			host.add("C:\\KID.COM", child_image);
			const std::string screen = run_image(image, &host);
			check(screen.contains("PXQ"), "EXEC runs a child and returns to the parent");
		}

		// The type of a constant decides how much of it travels: a decimal
		// literal with a U suffix that fits in 16 bits is an unsigned int, and
		// a cast narrows a constant the way the register would hold it. A
		// floating constant converted to an integer is folded where it is
		// written, as fixed-point code spells its constants.
		const char* constants =
			"int __int21(int ax, int bx, int cx, int dx);\n"
			"void say(int ok) { __int21(0x0200, 0, 0, ok ? 'Y' : 'N'); }\n"
			"int main(void) {\n"
			"  long fraction = (long)(1.02 * 65536);\n"
			"  __int21(0x0200, 0, 0, '[');\n"
			"  say(sizeof(65535u) == 2); say(sizeof(40000u) == 2); say(sizeof(40000) == 4);\n"
			"  say(((unsigned)0x8000 >> 15) == 1); say((unsigned char)0x1ff == 255); say((char)0x80 < 0);\n"
			"  say(fraction == 66846L);\n"
			"  __int21(0x0200, 0, 0, ']');\n"
			"  return 0;\n"
			"}\n";
		check(compile_text(constants, image, "constants.c"), "the constant typing program compiles");
		if (!image.empty())
		{
			const std::string screen = run_image(image, nullptr);
			check(screen.contains("[YYYYYYY]"), "constants keep the type and width C gives them");
		}

		// A structure assigned whole, which the generated code copies as a
		// block, and storage that starts zeroed, which the startup clears.
		const char* copies = "int __int21(int ax, int bx, int cx, int dx);\n"
							 "struct pair { int a; long b; char tag[5]; };\n"
							 "struct pair first, second;\n"
							 "char zeroed[20000];\n"
							 "int main(void) {\n"
							 "  struct pair local;\n"
							 "  first.a = 7; first.b = 70000; first.tag[0] = 'p'; first.tag[4] = 'q';\n"
							 "  local = first; second = local; local.a = 1;\n"
							 "  zeroed[19999] = 5;\n"
							 "  __int21(0x0200, 0, 0, second.a == 7 && second.b == 70000 && second.tag[4] == 'q' &&\n"
							 "    local.a == 1 && first.a == 7 && zeroed[0] == 0 ? 'S' : 'N');\n"
							 "  return zeroed[19999];\n"
							 "}\n";
		check(compile_text(copies, image, "copies.c"), "the structure copy program compiles");
		if (!image.empty())
		{
			int code = -1;
			const std::string screen = run_image(image, nullptr, &code);
			check(screen.contains('S') && code == 5, "a structure is copied whole, and zeroed storage starts zeroed");
		}

		// What main returns is the exit code: loops, a switch, structures, a
		// local array, a string and recursion add up to 252.
		const char* exits = "int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }\n"
							"int counter;\n"
							"int scale(int v, int f) { return (v * f) >> 2; }\n"
							"struct point { int x; int y; };\n"
							"struct point grid[4];\n"
							"int total(int *values, int count) {\n"
							"  int sum; int i; sum = 0;\n"
							"  for (i = 0; i < count; i = i + 1) sum = sum + values[i];\n"
							"  return sum;\n"
							"}\n"
							"int length(char *s) { int n; n = 0; while (*s) { n = n + 1; s = s + 1; } return n; }\n"
							"int main(void) {\n"
							"  int i; int sum; int local[4]; char *text;\n"
							"  sum = 0;\n"
							"  for (i = 0; i < 10; i = i + 1) sum = sum + scale(i, 6);\n"
							"  counter = 0;\n"
							"  while (counter < 5) counter = counter + 1;\n"
							"  switch (counter) { case 4: return 1; case 5: break; default: return 2; }\n"
							"  for (i = 0; i < 4; i = i + 1) { local[i] = i * 2; grid[i].x = i; grid[i].y = i + 1; }\n"
							"  sum = sum + total(local, 4);\n"
							"  for (i = 0; i < 4; i = i + 1) sum = sum + grid[i].x * grid[i].y;\n"
							"  text = \"abcdef\";\n"
							"  sum = sum + length(text);\n"
							"  return sum + fib(12) + counter;\n"
							"}\n";
		check(compile_text(exits, image, "exits.c"), "the exit code program compiles");
		if (!image.empty())
		{
			int code = -1;
			run_image(image, nullptr, &code);
			check_equal(uint32_t(code), 252, "what main returns is the exit code");
		}

		// Files in a folder of the host's, made, written, read back, deleted
		// and gone; calls through a table of pointers; and a program that ends
		// with AH=4Ch from below main.
		const char* files = "int __int21(int ax, int bx, int cx, int dx);\n"
							"extern int __cf;\n"
							"typedef int (*step_t)(int);\n"
							"int twice(int v) { return v + v; }\n"
							"int thrice(int v) { return v * 3; }\n"
							"step_t steps[2] = { twice, thrice };\n"
							"void finish(int code) { __int21(0x4c00 + code, 0, 0, 0); }\n"
							"int main(void) {\n"
							"  char buffer[8]; int file; int got;\n"
							"  file = __int21(0x3c00, 0, 0, (int)\"ROUND.TXT\");\n"
							"  if (__cf) return 1;\n"
							"  __int21(0x4000, file, 3, (int)\"abc\");\n"
							"  __int21(0x3e00, file, 0, 0);\n"
							"  file = __int21(0x3d00, 0, 0, (int)\"ROUND.TXT\");\n"
							"  got = __int21(0x3f00, file, 8, (int)buffer);\n"
							"  __int21(0x3e00, file, 0, 0);\n"
							"  __int21(0x4100, 0, 0, (int)\"ROUND.TXT\");\n"
							"  if (__cf) return 2;\n"
							"  if (got != 3 || buffer[2] != 'c') return 3;\n"
							"  __int21(0x3d00, 0, 0, (int)\"ROUND.TXT\");\n"
							"  if (!__cf) return 4;\n"
							"  finish(steps[0](steps[1](7)));\n"
							"  return 5;\n"
							"}\n";
		const scratch_folder scratch;
		folder_host drive;
		check(compile_text(files, image, "files.c"), "the file round trip program compiles");
		if (!image.empty() && !scratch.path().empty() && drive.set_root(scratch.path().string().c_str()))
		{
			int code = -1;
			run_image(image, &drive, &code);
			check_equal(uint32_t(code), 42,
			            "files through a host folder, calls through pointers and an exit from below main");
		}

		// Small-model MZ .EXE: separate code and data segments with 50 KiB BSS.
		const char* small_exe = "int seed = 10;\n"
								"char big[50000];\n"
								"static int bump(int v) { return v + 32; }\n"
								"int (*fn)(int) = bump;\n"
								"int main(void) {\n"
								"  if ((unsigned)&seed == 0 || (unsigned)&bump == 0) return 1;\n"
								"  if (big[0] != 0 || big[49999] != 0) return 2;\n"
								"  if (__seg() == __psp()) return 3;\n"
								"  big[49999] = (char)fn(seed);\n"
								"  return big[49999];\n"
								"}\n";
		const compiled exe_out = compile_source(small_exe, "small.c", 2, DDC_DOS_EXE);
		check(exe_out.ok && exe_out.image.size() >= 32 && exe_out.image[0] == 'M' && exe_out.image[1] == 'Z',
		      "small-model MZ .EXE compiles with 50 KiB BSS");
		if (exe_out.ok)
		{
			int code = -1;
			run_image(exe_out.image, nullptr, &code);
			check_equal(uint32_t(code), 42, "small-model MZ .EXE runs on the target CPU");
		}
	}

	// What ddc says about a program it refuses - as JSON, which carries each
	// diagnostic's code, then as text - or nothing if it compiled after all.
	std::string refusal(const char* source)
	{
		const compiled result = compile_source(source, "refused.c");
		return result.ok ? "" : result.json + result.diagnostics;
	}

	// What ddc refuses to compile for DOS, each with the code that says why.
	void test_compiler_refusals()
	{
		const auto refused = [](const char* source, const char* code)
		{
			return refusal(source).find(std::string("\"code\":\"") + code + "\"") != std::string::npos;
		};

		check(refused("long half(long v) { double d = v; return (long)(d / 2); }\n"
		              "int main(void) { return (int)half(4); }\n",
		              "ddc.limit.floating-point"),
		      "floating point at run time is refused");
		check(refused("struct p { int x; };\nint f(struct p v) { return v.x; }\nint main(void) { return 0; }\n",
		              "ddc.limit.aggregate-argument"),
		      "a structure parameter is refused");
		check(refused("struct p { int x; };\nstruct p f(void) { struct p r; r.x = 1; return r; }\n"
		              "int main(void) { struct p q; q = f(); return q.x; }\n",
		              "ddc.limit.aggregate-return"),
		      "returning a structure is refused");
		check(refused("char big[40000];\nchar more[25000];\nint main(void) { return big[0] + more[0]; }\n",
		              "ddc.dos.image-too-large"),
		      "a program that does not fit one 64 KiB segment is refused");
		check(refused("int missing(int v);\nint main(void) { return missing(1); }\n", "ddc.dos.undefined-symbol"),
		      "a function nothing defines is refused");
		check(refused("int first(int a, ...) { int b = a; return *__args(b); }\n"
		              "int main(void) { return first(1, 2); }\n",
		              "ddc.sema.invalid-args-builtin"),
		      "__args of anything but a parameter is refused");
		check(refused("struct s { char c; _Alignas(4) int i; };\nstruct s v;\nint main(void) { return v.i; }\n",
		              "ddc.limit.over-alignment"),
		      "alignment past a word is refused");
		check(refusal("int main(void)\n{\n\tdouble d = 2;\n\treturn (int)d;\n}\n").find("refused.c(3,") !=
		          std::string::npos,
		      "a refusal names the file and the line");
	}

	// A key travels from the host through the keyboard controller, IRQ 1 and
	// the BIOS before anything can read it. Pushing straight into the BIOS
	// buffer, as test_shell does, skips all of that.
	void test_keyboard()
	{
		{
			machine m;
			m.start_shell();

			const machine_key typed[] = {machine_key::v, machine_key::e, machine_key::r, machine_key::enter};
			for (const machine_key key : typed)
			{
				m.key_down(key);
				m.key_up(key);
			}
			for (int frame = 0; frame < 4; ++frame) m.exec(m.cycles_per_frame());

			char screen[8192] = {};
			m.text_screen(screen, sizeof(screen));
			check(strstr(screen, "DOS 5.00") != nullptr, "typing at the prompt reaches the shell");
		}

		{
			// mov ah,0 / int 16h / mov dl,al / mov ah,2 / int 21h / exit
			// clang-format off
			const uint8_t com[] = {
				0xb4, 0x00, 0xcd, 0x16, 0x88, 0xc2, 0xb4, 0x02, 0xcd, 0x21,
				0xb8, 0x00, 0x4c, 0xcd, 0x21
			};
			// clang-format on
			machine m;
			check(m.load_program(com, sizeof(com), "C:\\KEY.COM", ""), "the key test program loads");

			// It waits for a key, so it should still be running.
			m.exec(m.cycles_per_frame());
			check(!m.exited(), "INT 16h waits for a key rather than returning one");

			m.key_down(machine_key::a);
			m.key_up(machine_key::a);
			for (int frame = 0; frame < 4 && !m.exited(); ++frame) m.exec(m.cycles_per_frame());

			check(m.exited(), "the program continued once a key arrived");
			char screen[8192] = {};
			m.text_screen(screen, sizeof(screen));
			check(strchr(screen, 'a') != nullptr, "a running program reads the key through INT 9 and INT 16h");
		}

		{
			// What the BIOS buffers for a key pressed with modifiers held: the
			// single word a program reads back, 0 for none, FFFFh for several.
			machine m;
			machine_state& s = m.state();
			const auto press = [&](const std::vector<machine_key>& held, machine_key key)
			{
				for (const machine_key k : held) m.key_down(k);
				m.key_down(key);
				m.key_up(key);
				for (const machine_key k : held) m.key_up(k);
				while (s.kbd.queue_count > 0) bios_keyboard_interrupt(s);
				uint16_t word = 0;
				uint32_t found = 0;
				int count = 0;
				while (bios_pop_key(s, word))
				{
					found = word;
					++count;
				}
				return count > 1 ? 0xffffu : found;
			};

			const machine_key shift = machine_key::left_shift;
			const machine_key ctrl = machine_key::left_ctrl;
			const machine_key alt = machine_key::left_alt;
			check_equal(press({}, machine_key::left_shift), 0, "Shift alone puts nothing in the buffer");
			check_equal(press({shift}, machine_key::a), 0x1e41, "Shift+A is one key, not two");
			check_equal(press({ctrl}, machine_key::c), 0x2e03, "Ctrl+C");
			check_equal(press({ctrl}, machine_key::enter), 0x1c0a, "Ctrl+Enter is a line feed");
			check_equal(press({alt}, machine_key::x), 0x2d00, "Alt+X has no character");
			check_equal(press({alt}, machine_key::num1), 0x7800, "Alt+1");
			check_equal(press({}, machine_key::f1), 0x3b00, "F1");
			check_equal(press({shift}, machine_key::f1), 0x5400, "Shift+F1");
			check_equal(press({ctrl}, machine_key::f1), 0x5e00, "Ctrl+F1");
			check_equal(press({alt}, machine_key::f10), 0x7100, "Alt+F10");
			check_equal(press({}, machine_key::f12), 0x8600, "F12");
			check_equal(press({ctrl}, machine_key::left), 0x7300, "Ctrl+Left");
			check_equal(press({ctrl}, machine_key::page_down), 0x7600, "Ctrl+PgDn");
			check_equal(press({}, machine_key::keypad_plus), 0x4e2b, "keypad + without NumLock");
			check_equal(press({}, machine_key::keypad7), 0x4700, "keypad 7 without NumLock is Home");
			check_equal(press({shift}, machine_key::left), 0x4b00, "Shift+Left is still an arrow");
			check_equal(press({}, machine_key::caps_lock), 0, "Caps Lock puts nothing in the buffer");
			check_equal(press({}, machine_key::q), 0x1051, "Caps Lock makes letters capitals");
		}

		// --keys types digits through the same table; the debug build once typed F-keys for them.
		check_equal(uint32_t(key_from_char('1')), uint32_t(machine_key::num1), "--keys types 1");
		check_equal(uint32_t(key_from_char('0')), uint32_t(machine_key::num0), "--keys types 0");
	}

	void test_disassembler()
	{
		machine m;
		machine_state& s = m.state();
		const uint8_t code[] = {0xb8, 0x34, 0x12, 0xcd, 0x21, 0x8b, 0x46, 0xfe, 0xf3, 0xa4};
		for (uint32_t i = 0; i < sizeof(code); ++i) s.memory[0x20000 + i] = code[i];

		disassembly line = disassemble(s, 0x2000, 0);
		check(strcmp(line.text, "mov ax,1234h") == 0, "disassembles mov r16,imm16");
		check_equal(line.length, 3, "mov r16,imm16 is three bytes");

		line = disassemble(s, 0x2000, 3);
		check(strcmp(line.text, "int 21h") == 0, "disassembles int");

		line = disassemble(s, 0x2000, 5);
		check(strcmp(line.text, "mov ax,[bp-02h]") == 0, "disassembles a signed displacement");

		line = disassemble(s, 0x2000, 8);
		check(strcmp(line.text, "rep movsb") == 0, "disassembles a repeated string op");

		const uint8_t wide[] = {
			0x0f, 0x84, 0x03, 0x00, // je near
			0x0f, 0x94, 0xc3,       // sete bl
			0x0f, 0xb6, 0xc3,       // movzx ax,bl
			0x0f, 0xba, 0xe8, 0x05, // bts ax,5
			0x64, 0xa0, 0x10, 0x00, // mov al,fs:[0010h]
		};
		for (uint32_t i = 0; i < sizeof(wide); ++i) s.memory[0x21000 + i] = wide[i];

		line = disassemble(s, 0x2100, 0);
		check(strcmp(line.text, "je 0007h") == 0, "disassembles a near jcc");
		check_equal(line.length, 4, "near jcc is four bytes");

		line = disassemble(s, 0x2100, 4);
		check(strcmp(line.text, "sete bl") == 0, "disassembles setcc");

		line = disassemble(s, 0x2100, 7);
		check(strcmp(line.text, "movzx ax,bl") == 0, "disassembles movzx");

		line = disassemble(s, 0x2100, 10);
		check(strcmp(line.text, "bts ax,05h") == 0, "disassembles bts");

		line = disassemble(s, 0x2100, 14);
		check(strcmp(line.text, "mov al,fs:[0010h]") == 0, "disassembles an fs override");

		// Long prefix runs cannot hang or overflow the stack.
		std::memset(s.memory + 0x22000, 0x26, 32);
		line = disassemble(s, 0x2200, 0);
		check(line.length == 1 && strcmp(line.text, "db 26h") == 0, "bounds repeated segment prefixes");
		std::memset(s.memory + 0x22020, 0xf3, 32);
		line = disassemble(s, 0x2200, 0x20);
		check(line.length == 1 && strcmp(line.text, "db F3h") == 0, "bounds repeated rep prefixes");
	}

	// A whole drive in memory, for the tests of handles, redirection and
	// COMMAND.COM /C: files and directories, wildcard searches, a console the
	// test can read back, and programs the host stands in for.
	class ram_host final : public host_services
	{
	public:
		std::map<std::string, std::string> files; // "C:\DIR\NAME.EXT" -> contents
		std::set<std::string> directories = {"C:\\"};
		bool takes_console = false;
		bool console_is_terminal = true;
		std::string console;
		std::map<std::string, int> natives; // name -> exit code
		std::string native_tail;

		int file_open(const char* path, int) override { return files.count(path) != 0 ? open(path) : -1; }

		int file_create(const char* path, uint8_t) override
		{
			files[path].clear();
			return open(path);
		}

		void file_close(int handle) override
		{
			if (valid(handle)) open_[handle].used = false;
		}

		int file_read(int handle, uint8_t* buffer, int length) override
		{
			if (!valid(handle)) return -1;
			const std::string& data = files[open_[handle].path];
			int copied = 0;
			while (copied < length && open_[handle].position < data.size())
				buffer[copied++] = uint8_t(data[open_[handle].position++]);
			return copied;
		}

		int file_write(int handle, const uint8_t* buffer, int length) override
		{
			if (!valid(handle)) return -1;
			std::string& data = files[open_[handle].path];
			for (int i = 0; i < length; ++i)
			{
				size_t& at = open_[handle].position;
				if (at < data.size()) data[at] = char(buffer[i]);
				else data += char(buffer[i]);
				++at;
			}
			return length;
		}

		int32_t file_seek(int handle, int32_t offset, int origin) override
		{
			if (!valid(handle)) return -1;
			const int32_t base = origin == 1   ? int32_t(open_[handle].position)
			                     : origin == 2 ? int32_t(files[open_[handle].path].size())
			                                   : 0;
			open_[handle].position = size_t(int64_t(base) + offset);
			return int32_t(open_[handle].position);
		}

		bool file_truncate(int handle) override
		{
			if (!valid(handle)) return false;
			files[open_[handle].path].resize(open_[handle].position);
			return true;
		}

		bool file_delete(const char* path) override { return files.erase(path) != 0; }

		bool file_rename(const char* from, const char* to) override
		{
			if (files.count(from) == 0 || files.count(to) != 0) return false;
			files[to] = files[from];
			files.erase(from);
			return true;
		}

		bool file_info(const char* path, host_file_info& info) override
		{
			const bool file = files.count(path) != 0;
			if (!file && directories.count(path) == 0) return false;
			fill(path, file, info);
			return true;
		}

		bool file_set_attributes(const char* path, uint8_t) override { return files.count(path) != 0; }

		int find_first(const char* pattern, uint8_t, host_file_info& info) override
		{
			const std::string text = pattern;
			const size_t slash = text.rfind('\\');
			const std::string directory = text.substr(0, slash + 1);
			const std::string mask = text.substr(slash + 1);
			for (int i = 0; i < 32; ++i)
			{
				if (searches_[i].used) continue;
				searches_[i] = search();
				for (const auto& [path, contents] : files)
				{
					(void)contents;
					if (!path.starts_with(directory)) continue;
					const std::string name = path.substr(directory.size());
					if (!name.contains('\\') && matches(mask, name)) searches_[i].names.push_back(path);
				}
				if (searches_[i].names.empty()) return -1;
				searches_[i].used = true;
				fill(searches_[i].names[0], true, info);
				searches_[i].next = 1;
				return i;
			}
			return -1;
		}

		bool find_next(int search, host_file_info& info) override
		{
			if (search < 0 || search >= 32 || !searches_[search].used) return false;
			if (searches_[search].next >= searches_[search].names.size())
			{
				searches_[search].used = false;
				return false;
			}
			fill(searches_[search].names[searches_[search].next++], true, info);
			return true;
		}

		void find_close(int search) override
		{
			if (search >= 0 && search < 32) searches_[search].used = false;
		}

		int open_searches() const
		{
			int count = 0;
			for (const search& s : searches_) count += s.used ? 1 : 0;
			return count;
		}

		bool make_directory(const char* path) override { return directories.insert(path).second; }
		bool remove_directory(const char* path) override { return directories.erase(path) != 0; }
		bool directory_exists(const char* path) override { return directories.count(path) != 0; }
		uint32_t free_space() override { return 0x100000; }

		void clock(int& year, int& month, int& day, int& weekday, int& hour, int& minute, int& second,
		           int& hundredths) override
		{
			year = 1988;
			month = 6;
			day = 15;
			weekday = 3;
			hour = 12;
			minute = second = hundredths = 0;
		}

		bool console_write(int, const uint8_t* data, int length) override
		{
			if (!takes_console) return false;
			console.append(reinterpret_cast<const char*>(data), size_t(length));
			return true;
		}

		int console_read(uint8_t*, int) override { return takes_console ? 0 : -1; }
		bool console_is_device(int) override { return console_is_terminal; }

		int run_native(const char* name, const char* tail, const char*) override
		{
			const auto found = natives.find(name);
			if (found == natives.end()) return -1;
			native_tail = tail;
			return found->second;
		}

		std::string video; // what INT 10h wrote, in order
		void video_text(uint8_t character) override { video.push_back(char(character)); }

	private:
		struct open_file
		{
			std::string path;
			size_t position = 0;
			bool used = false;
		};

		struct search
		{
			std::vector<std::string> names;
			size_t next = 0;
			bool used = false;
		};

		open_file open_[32];
		search searches_[32];

		bool valid(int handle) const { return handle >= 0 && handle < 32 && open_[handle].used; }

		int open(const char* path)
		{
			for (int i = 0; i < 32; ++i)
			{
				if (open_[i].used) continue;
				open_[i] = open_file{path, 0, true};
				return i;
			}
			return -1;
		}

		void fill(const std::string& path, bool file, host_file_info& info)
		{
			info = host_file_info();
			snprintf(info.name, sizeof(info.name), "%s", path.substr(path.rfind('\\') + 1).c_str());
			info.size = file ? uint32_t(files[path].size()) : 0;
			info.directory = !file;
			info.attributes = file ? 0x20 : 0x10;
		}

		// DOS wildcards: "*.*" is every name, and otherwise * and ? as usual.
		static bool matches(const std::string& mask, const std::string& name)
		{
			if (mask == "*.*") return true;
			size_t m = 0;
			size_t n = 0;
			size_t star = std::string::npos;
			size_t resume = 0;
			while (n < name.size())
			{
				if (m < mask.size() && (mask[m] == '?' || mask[m] == name[n]))
				{
					++m;
					++n;
				}
				else if (m < mask.size() && mask[m] == '*')
				{
					star = m++;
					resume = n;
				}
				else if (star != std::string::npos)
				{
					m = star + 1;
					n = ++resume;
				}
				else return false;
			}
			while (m < mask.size() && mask[m] == '*') ++m;
			return m == mask.size();
		}
	};

	// Runs a compiled program as C:\TEST.COM on a host until it ends.
	machine* run_on(machine& m, const std::vector<uint8_t>& image, host_services& host)
	{
		m.set_host(&host);
		if (!m.load_program(image.data(), uint32_t(image.size()), "C:\\TEST.COM", "")) return nullptr;
		for (int frame = 0; frame < 2000 && !m.exited(); ++frame) m.exec(m.cycles_per_frame());
		return &m;
	}

	// The handle table in each PSP, the system file table behind it, devices
	// by name, names cut to 8.3, and the top of memory a C runtime sizes its
	// heap from.
	void test_dos_handles()
	{
		{
			// A COM program and an EXE both get all the memory there is, and
			// PSP:0002 has to say so.
			machine m;
			const uint8_t com[] = {0xcd, 0x20};
			m.load_program(com, sizeof(com), "C:\\T.COM", "");
			machine_state& s = m.state();
			uint16_t psp = s.dos.psp_segment;
			check_equal(read16(s, psp, 2), uint16_t(psp + read16(s, uint16_t(psp - 1), 3)),
			            "PSP:0002 is the end of a COM program's block");

			uint8_t exe[0x22] = {'M', 'Z', 0x22, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x10, 0x00, 0xff, 0xff};
			exe[0x20] = 0xcd;
			exe[0x21] = 0x20;
			m.load_program(exe, sizeof(exe), "C:\\T.EXE", "");
			psp = s.dos.psp_segment;
			check_equal(read16(s, psp, 2), uint16_t(psp + read16(s, uint16_t(psp - 1), 3)),
			            "PSP:0002 is the end of an EXE program's block");
			check(read16(s, psp, 2) > 0x9000, "an EXE asking for everything gets everything");
		}

		const char* handles = "int __int21(int ax, int bx, int cx, int dx);\n"
							  "int main(void) {\n"
							  "  int h = __int21(0x3c00, 0, 0, (int)\"OUT.TXT\");\n"
							  "  int d;\n"
							  "  __int21(0x4000, h, 2, (int)\"AB\");\n"
							  "  d = __int21(0x4500, h, 0, 0);\n"
							  "  __int21(0x4000, d, 1, (int)\"C\");\n"
							  "  __int21(0x3e00, d, 0, 0);\n"
							  "  __int21(0x4600, h, 1, 0);\n"
							  "  __int21(0x0900, 0, 0, (int)\"D$\");\n"
							  "  __int21(0x3e00, h, 0, 0);\n"
							  "  h = __int21(0x3c00, 0, 0, (int)\"LONGFILENAME.TEXT\");\n"
							  "  __int21(0x3e00, h, 0, 0);\n"
							  "  h = __int21(0x3d01, 0, 0, (int)\"NUL\");\n"
							  "  __int21(0x4000, h, 5, (int)\"lost!\");\n"
							  "  __int21(0x3e00, h, 0, 0);\n"
							  "  return 0;\n"
							  "}\n";
		std::vector<uint8_t> image;
		check(compile_text(handles, image, "handles.c"), "the handles program compiles");
		if (!image.empty())
		{
			ram_host host;
			machine m;
			run_on(m, image, host);
			check(host.files["C:\\OUT.TXT"] == "ABCD",
			      "a duplicated handle and a forced one share the file and its position");
			check(host.files.count("C:\\LONGFILE.TEX") != 0, "a created name is cut to 8.3");
			check(host.files.count("C:\\NUL") == 0, "NUL is the device, in any directory");
			int open = 0;
			for (const dos_file& file : m.state().dos.files) open += file.references > 0 && !file.permanent ? 1 : 0;
			check(open == 0, "a program's files are all closed when it ends");
		}
	}

	// COMMAND.COM /C, carried out natively: built-in commands, redirection, a
	// program found along PATH and its exit code, a host's own program, and
	// the console a host takes over.
	void test_command_line()
	{
		const char* kid = "int __int21(int ax, int bx, int cx, int dx);\n"
						  "int main(void) {\n"
						  "  unsigned char *tail = (unsigned char *)0x80;\n"
						  "  __int21(0x4000, 1, tail[0], 0x81);\n"
						  "  return 3;\n"
						  "}\n";
		const char* parent = "int __int21(int ax, int bx, int cx, int dx);\n"
							 "unsigned __seg(void);\n"
							 "extern int __cf;\n"
							 "char tail[130];\n"
							 "unsigned block[7];\n"
							 "int run(char *line) {\n"
							 "  int n = 0;\n"
							 "  while (line[n] != 0) { tail[n + 1] = line[n]; ++n; }\n"
							 "  tail[0] = n; tail[n + 1] = 13;\n"
							 "  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();\n"
							 "  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();\n"
							 "  __int21(0x4b00, (int)block, 0, (int)\"C:\\\\COMMAND.COM\");\n"
							 "  if (__cf) return 9;\n"
							 "  return __int21(0x4d00, 0, 0, 0) & 0xff;\n"
							 "}\n"
							 "int main(void) {\n"
							 "  int code;\n"
							 "  run(\" /C echo hello > HELLO.TXT\");\n"
							 "  run(\" /C copy /b A.TXT+B.TXT C.TXT\");\n"
							 "  run(\" /C ren C.TXT D.TXT\");\n"
							 "  run(\" /C del A.TXT\");\n"
							 "  run(\" /C if exist D.TXT echo yes> E.TXT\");\n"
							 "  run(\" /C if not exist A.TXT type B.TXT > F.TXT\");\n"
							 "  code = run(\" /C kid one two>KID.TXT\");\n"
							 "  __int21(0x0200, 0, 0, '0' + code);\n"
							 "  code = run(\" /C tool x\");\n"
							 "  __int21(0x0200, 0, 0, '0' + code);\n"
							 "  code = run(\" /C nosuch\");\n"
							 "  __int21(0x0200, 0, 0, '0' + code);\n"
							 "  return 0;\n"
							 "}\n";

		std::vector<uint8_t> kid_image;
		std::vector<uint8_t> image;
		check(compile_text(kid, kid_image, "kid.c"), "the child program compiles");
		check(compile_text(parent, image, "command.c"), "the COMMAND.COM /C program compiles");
		if (kid_image.empty() || image.empty()) return;

		ram_host host;
		host.files["C:\\A.TXT"] = "aa";
		host.files["C:\\B.TXT"] = "bb";
		host.directories.insert("C:\\BIN");
		host.files["C:\\BIN\\KID.COM"].assign(kid_image.begin(), kid_image.end());
		host.natives["TOOL"] = 7;
		host.takes_console = true;

		machine m;
		const char* environment[] = {"COMSPEC=C:\\COMMAND.COM", "PATH=C:\\BIN"};
		m.set_environment(environment, 2);
		run_on(m, image, host);
		check(host.files["C:\\HELLO.TXT"] == "hello\r\n", "ECHO with its output redirected to a file");
		check(host.files["C:\\D.TXT"] == "aabb", "COPY /B joins files, and REN renames the result");
		check(host.files.count("C:\\A.TXT") == 0 && host.files.count("C:\\C.TXT") == 0, "DEL deletes");
		check(host.files["C:\\E.TXT"] == "yes\r\n", "IF EXIST runs the rest of the line");
		check(host.files["C:\\F.TXT"] == "bb", "IF NOT EXIST, and TYPE redirected");
		check(host.files["C:\\KID.TXT"] == " one two", "a program found along PATH gets its tail and its redirection");
		check(host.console == "        1 File(s) copied\r\n37Bad command or file name\r\n1",
		      "the exit codes of a program, a host's program and a bad command reach the caller");
		check(host.native_tail == " x", "a host's own program gets the command tail");
		check(host.console.contains("Bad command or file name"), "a bad command is reported");

		// ECHO's delimiter, >> after the ^Z COPY leaves, and DEL asking
		// before it empties a directory - with no answer to read, it does not.
		const char* more = "int __int21(int ax, int bx, int cx, int dx);\n"
						   "unsigned __seg(void);\n"
						   "extern int __cf;\n"
						   "char tail[130];\n"
						   "unsigned block[7];\n"
						   "int run(char *line) {\n"
						   "  int n = 0;\n"
						   "  while (line[n] != 0) { tail[n + 1] = line[n]; ++n; }\n"
						   "  tail[0] = n; tail[n + 1] = 13;\n"
						   "  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();\n"
						   "  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();\n"
						   "  __int21(0x4b00, (int)block, 0, (int)\"C:\\\\COMMAND.COM\");\n"
						   "  return 0;\n"
						   "}\n"
						   "int main(void) {\n"
						   "  run(\" /C echo .done> DOT.TXT\");\n"
						   "  run(\" /C echo.> BLANK.TXT\");\n"
						   "  run(\" /C echo y.obj >> X.RSP\");\n"
						   "  run(\" /C del KEEP\\\\*.*\");\n"
						   "  run(\" /C del GONE < YES.TXT\");\n"
						   "  run(\" /C del *.LOG\");\n"
						   "  return 0;\n"
						   "}\n";
		check(compile_text(more, image, "command2.c"), "the second COMMAND.COM /C program compiles");
		if (!image.empty())
		{
			ram_host second;
			second.files["C:\\X.RSP"] = std::string("a.obj\r\n\x1a", 8);
			second.directories.insert("C:\\KEEP");
			second.directories.insert("C:\\GONE");
			second.files["C:\\KEEP\\A.TXT"] = "a";
			second.files["C:\\GONE\\B.TXT"] = "b";
			second.files["C:\\YES.TXT"] = "y\r\n";
			second.files["C:\\A.LOG"] = "1";
			second.files["C:\\B.LOG"] = "2";
			second.takes_console = true;
			machine again;
			const char* second_environment[] = {"COMSPEC=C:\\COMMAND.COM"};
			again.set_environment(second_environment, 1);
			run_on(again, image, second);
			check(second.files["C:\\DOT.TXT"] == ".done\r\n", "ECHO keeps a delimiter after a blank");
			check(second.files["C:\\BLANK.TXT"] == "\r\n", "ECHO. prints an empty line");
			check(second.files["C:\\X.RSP"] == "a.obj\r\ny.obj\r\n", ">> appends over a ^Z that ends the file");
			check(second.files.count("C:\\KEEP\\A.TXT") == 1 &&
			          second.console.contains("All files in directory will be deleted!"),
			      "DEL *.* asks first, and does nothing without a yes");
			check(second.files.count("C:\\GONE\\B.TXT") == 0, "DEL of a directory empties it after a yes");
			check(second.files.count("C:\\A.LOG") == 0 && second.files.count("C:\\B.LOG") == 0,
			      "DEL of some files does not ask");
		}

		// Without a host that has taken it, the console is the screen again.
		machine screen;
		const char* hello = "int __int21(int ax, int bx, int cx, int dx);\n"
							"int main(void) { __int21(0x0900, 0, 0, (int)\"on the screen$\"); return 0; }\n";
		check(compile_text(hello, image, "screen.c"), "the screen program compiles");
		ram_host plain;
		run_on(screen, image, plain);
		char text[4096] = {};
		screen.text_screen(text, sizeof(text));
		check(strstr(text, "on the screen") != nullptr, "the console stays on the screen by default");
	}

	// What a child is given: its own copy of the environment with its path at
	// the end, AH=47h's directory as DOS returns it, AH=29h, and searches that
	// are abandoned without running the host out of them.
	void test_dos_services()
	{
		const char* waits = "int main(void) { for (;;) {} return 0; }\n";
		const char* parent = "int __int21(int ax, int bx, int cx, int dx);\n"
							 "unsigned __seg(void);\n"
							 "unsigned block[7];\n"
							 "char tail[2];\n"
							 "int main(void) {\n"
							 "  tail[0] = 0; tail[1] = 13;\n"
							 "  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();\n"
							 "  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();\n"
							 "  __int21(0x4b00, (int)block, 0, (int)\"C:\\\\SUB\\\\WAITS.COM\");\n"
							 "  return 0;\n"
							 "}\n";
		std::vector<uint8_t> waits_image;
		std::vector<uint8_t> image;
		check(compile_text(waits, waits_image, "waits.c"), "the waiting child compiles");
		check(compile_text(parent, image, "envparent.c"), "the environment parent compiles");
		if (!waits_image.empty() && !image.empty())
		{
			ram_host host;
			host.directories.insert("C:\\SUB");
			host.files["C:\\SUB\\WAITS.COM"].assign(waits_image.begin(), waits_image.end());
			machine m;
			const char* environment[] = {"COMSPEC=C:\\COMMAND.COM", "TOOL=1"};
			m.set_environment(environment, 2);
			m.set_host(&host);
			m.load_program(image.data(), uint32_t(image.size()), "C:\\TEST.COM", "");
			for (int frame = 0; frame < 20; ++frame) m.exec(m.cycles_per_frame());

			machine_state& s = m.state();
			const uint16_t child = s.dos.psp_segment;
			const uint16_t child_environment = read16(s, child, 0x2c);
			const uint16_t parent_environment = read16(s, read16(s, child, 0x16), 0x2c);
			std::string strings;
			uint16_t offset = 0;
			while (offset < 400 &&
			       !(read8(s, child_environment, offset) == 0 && strings.size() > 0 && strings.back() == '\n'))
			{
				const uint8_t ch = read8(s, child_environment, offset++);
				strings += ch == 0 ? '\n' : char(ch);
			}
			char path[64] = {};
			read_string(s, child_environment, uint16_t(offset + 3), path, sizeof(path));
			check(child_environment != parent_environment, "a child gets its own copy of the environment");
			check(strings.contains("TOOL=1"), "the copy has the parent's variables");
			check(strcmp(path, "C:\\SUB\\WAITS.COM") == 0, "and the child's own path after them");
		}

		// AH=47h: no drive and no leading backslash.
		{
			ram_host host;
			host.directories.insert("C:\\SUB");
			machine m;
			m.set_host(&host);
			const uint8_t com[] = {0xcd, 0x20};
			m.load_program(com, sizeof(com), "C:\\T.COM", "");
			check(m.set_current_directory("C:\\SUB"), "the current directory can be set");
			machine_state& s = m.state();
			s.cpu.set_ah(0x47);
			s.cpu.set_dl(0);
			s.cpu.set_ds(0x2000);
			s.cpu.set_si(0);
			// The service writes its answer and the status into an IRET frame.
			s.cpu.set_ss(0x3000);
			s.cpu.set_sp(0x100);
			dos_interrupt(s, 0x21);
			char text[64] = {};
			read_string(s, 0x2000, 0, text, sizeof(text));
			check(strcmp(text, "SUB") == 0, "AH=47h gives the directory without a leading backslash");
		}

		// AH=29h: the drive, the name and the extension, padded with spaces.
		{
			machine m;
			const uint8_t com[] = {0xcd, 0x20};
			m.load_program(com, sizeof(com), "C:\\T.COM", "");
			machine_state& s = m.state();
			// Parses `name` with `flags` into an FCB that starts out holding
			// drive 3, FOO.BAK and FFh in bytes 0Ch-0Fh; gives what the FCB
			// then holds and how far the parse went.
			const auto parse = [&](const char* name, uint8_t flags, std::string& fcb, int& used)
			{
				const size_t length = std::strlen(name);
				for (size_t i = 0; i <= length; ++i) write8(s, 0x2000, uint16_t(i), uint8_t(name[i]));
				const uint8_t before[16] = {3,   'F', 'O', 'O', ' ',  ' ',  ' ',  ' ',
				                            ' ', 'B', 'A', 'K', 0xff, 0xff, 0xff, 0xff};
				for (int i = 0; i < 16; ++i) write8(s, 0x2000, uint16_t(0x100 + i), before[i]);
				s.cpu.set_ax(uint16_t(0x2900 | flags));
				s.cpu.set_ds(0x2000);
				s.cpu.set_si(0);
				s.cpu.set_es(0x2000);
				s.cpu.set_di(0x100);
				dos_interrupt(s, 0x21);
				fcb.clear();
				for (int i = 0; i < 16; ++i) fcb += char(read8(s, 0x2000, uint16_t(0x100 + i)));
				used = s.cpu.si();
				return s.cpu.al();
			};
			std::string fcb;
			int used = 0;
			check(parse(" a:file.t*", 1, fcb, used) == 1 && fcb[0] == 1 && fcb.compare(1, 11, "FILE    T??") == 0,
			      "AH=29h parses a drive, a name and a wildcard, and reports the wildcard");
			check(fcb.compare(12, 4, std::string(4, '\0')) == 0, "AH=29h clears the four bytes after the extension");
			check(parse(" \tfoo.txt", 0, fcb, used) == 0 && fcb.compare(1, 11, "FOO     TXT") == 0 && used == 9,
			      "AH=29h passes blanks and tabs even without AL bit 0");
			check(parse("foo.c", 0x0e, fcb, used) == 0 && fcb[0] == 3 && fcb.compare(1, 11, "FOO     C  ") == 0,
			      "a given extension is padded with blanks, not merged with the default");
			check(parse("bar", 0x0e, fcb, used) == 0 && fcb.compare(1, 11, "BAR     BAK") == 0,
			      "with no extension given, the default stays");
			check(parse("bar.", 0x0e, fcb, used) == 0 && fcb.compare(1, 11, "BAR        ") == 0,
			      "a dot with nothing after it blanks the extension");
			check(parse(" ; x.y", 1, fcb, used) == 0 && fcb.compare(1, 11, "X       Y  ") == 0,
			      "AL bit 0 passes one separator among the blanks");
			check(parse("1:x", 0, fcb, used) == 0xff && used == 3 && fcb.compare(1, 11, "X          ") == 0,
			      "a bad drive is reported and passed over");
			check(parse("verylongname.text", 0, fcb, used) == 0 && fcb.compare(1, 11, "VERYLONGTEX") == 0 && used == 17,
			      "a long name and extension are cut, and the rest passed over");
		}

		// Standard input redirected to a file: the input status calls say
		// there is nothing more at its end, so emptying the keyboard with
		// while (kbhit()) getch() stops there.
		{
			const char* drain = "int __int21(int ax, int bx, int cx, int dx);\n"
								"int main(void) {\n"
								"  int h;\n"
								"  int n;\n"
								"  int ok;\n"
								"  h = __int21(0x3d00, 0, 0, (int)\"C:\\\\IN.TXT\");\n"
								"  __int21(0x4600, h, 0, 0);\n"
								"  ok = (__int21(0x4406, 0, 0, 0) & 0xff) == 0xff;\n"
								"  for (n = 0; n < 100 && (__int21(0x0b00, 0, 0, 0) & 0xff) != 0; n = n + 1)"
								" __int21(0x0800, 0, 0, 0);\n"
								"  ok = ok && n == 3 && (__int21(0x4406, 0, 0, 0) & 0xff) == 0;\n"
								"  ok = ok && (__int21(0x0600, 0, 0, 0xff) & 0xff) == 0;\n"
								"  __int21(0x0200, 0, 0, ok ? 'E' : 'N');\n"
								"  return 0;\n"
								"}\n";
			check(compile_text(drain, image, "drain.c"), "the input status program compiles");
			ram_host host;
			host.files["C:\\IN.TXT"] = "abc";
			host.takes_console = true;
			machine m;
			run_on(m, image, host);
			check(host.console == "E", "AH=0Bh, AX=4406h and AH=06h find the end of redirected input");
		}

		// A program walking a directory, which for each name it finds also
		// asks after other files and abandons the search: its own walk is
		// stepped all along, so it is never the one given up.
		{
			const char* walk = "int __int21(int ax, int bx, int cx, int dx);\n"
							   "extern int __cf;\n"
							   "char mine[64];\n"
							   "char other[64];\n"
							   "int main(void) {\n"
							   "  int i;\n"
							   "  int walked = 0;\n"
							   "  __int21(0x1a00, 0, 0, (int)mine);\n"
							   "  __int21(0x4e00, 0, 0, (int)\"*.TXT\");\n"
							   "  for (i = 0; i < 30; i = i + 1) {\n"
							   "    __int21(0x1a00, 0, 0, (int)other);\n"
							   "    __int21(0x4e00, 0, 0, (int)\"*.DAT\");\n"
							   "    __int21(0x1a00, 0, 0, (int)mine);\n"
							   "    __int21(0x4f00, 0, 0, 0);\n"
							   "    if (!__cf) walked = walked + 1;\n"
							   "  }\n"
							   "  __int21(0x0200, 0, 0, walked == 30 ? 'W' : 'N');\n"
							   "  return 0;\n"
							   "}\n";
			check(compile_text(walk, image, "walk.c"), "the directory walk compiles");
			ram_host host;
			for (int i = 0; i < 31; ++i) host.files["C:\\F" + std::to_string(i) + ".TXT"] = "t";
			host.files["C:\\ONE.DAT"] = "d";
			host.files["C:\\TWO.DAT"] = "d";
			host.takes_console = true;
			machine m;
			run_on(m, image, host);
			check(host.console == "W", "a search in use outlives the ones abandoned around it");
		}

		// A program that only asks whether files exist never finishes its
		// searches; the host still does not run out of them.
		{
			const char* probe =
				"int __int21(int ax, int bx, int cx, int dx);\n"
				"extern int __cf;\n"
				"int main(void) {\n"
				"  int i;\n"
				"  int found = 0;\n"
				"  for (i = 0; i < 40; ++i) { __int21(0x4e00, 0, 0, (int)\"*.TXT\"); if (!__cf) ++found; }\n"
				"  for (i = 0; i < 40; ++i) { __int21(0x4e00, 0, 0, (int)\"ONE.TXT\"); if (!__cf) ++found; }\n"
				"  __int21(0x0200, 0, 0, found == 80 ? 'Y' : 'N');\n"
				"  return 0;\n"
				"}\n";
			check(compile_text(probe, image, "probe.c"), "the search program compiles");
			ram_host host;
			host.files["C:\\ONE.TXT"] = "1";
			host.files["C:\\TWO.TXT"] = "2";
			host.takes_console = true;
			machine m;
			run_on(m, image, host);
			check(host.console == "Y", "abandoned searches do not run the host out of searches");
			check(host.open_searches() <= dos_max_searches, "no more searches are left open than DOS keeps");
		}
	}

	// The names a search finds, in the order the host gives them.
	std::string search_names(host_services& host, const char* pattern, uint8_t attributes)
	{
		std::string names;
		host_file_info info;
		const int search = host.find_first(pattern, attributes, info);
		if (search < 0) return names;
		do
		{
			if (!names.empty()) names += ' ';
			names += info.name;
		} while (host.find_next(search, info));
		return names;
	}

	// How many entries of a host folder have a name, ignoring case - which on
	// a file system that keeps case apart can be more than one.
	int host_entries_named(const std::filesystem::path& folder, const char* name)
	{
		int count = 0;
		std::error_code error;
		for (const auto& entry : std::filesystem::directory_iterator(folder, error))
		{
			std::string text = entry.path().filename().string();
			for (char& c : text) c = char(std::toupper(static_cast<unsigned char>(c)));
			count += text == name ? 1 : 0;
		}
		return count;
	}

	bool host_entry_spelt(const std::filesystem::path& folder, const char* name)
	{
		std::error_code error;
		for (const auto& entry : std::filesystem::directory_iterator(folder, error))
			if (entry.path().filename().string() == name) return true;
		return false;
	}

	// The folder host against a real folder: DOS's view of the host's files -
	// names in upper case and 8.3, an alias for a long one, found whatever
	// their case; wildcards as DOS matches them; the attributes; a file that
	// another handle has open; and nothing outside the folder.
	void test_folder_host()
	{
		namespace fs = std::filesystem;
		const scratch_folder scratch;
		check(!scratch.path().empty(), "a scratch folder is made for the host's tests");
		if (scratch.path().empty()) return;

		const fs::path root = scratch.path() / "drive";
		std::error_code error;
		for (const char* folder : {"SUBDIR", "lower", "Long Directory"}) fs::create_directories(root / folder, error);
		// In this order: Windows numbers the aliases of a name as they are made.
		// clang-format off
		const std::pair<const char*, const char*> files[] = {
			{"GAME.EXE", "MZ"},          {"readme.txt", "read me"},           {"Mixed.Dat", "mixed"},
			{"NOEXT", "x"},              {"FILE1.TXT", "1"},                  {"FILE.TXT", ""},
			{"a.b", "ab"},               {"longfilename.text", "first"},      {"longfilename2.text", "second!"},
			{"my file.txt", "spaced"},   {"SUBDIR/INNER.TXT", "inner"},       {"lower/deep.txt", "deep"},
			{"Long Directory/x.txt", "x"}};
		// clang-format on
		for (const auto& [name, contents] : files)
		{
			std::ofstream out(root / name, std::ios::binary);
			out << contents;
		}
		{
			std::ofstream out(scratch.path() / "outside.txt", std::ios::binary);
			out << "outside";
		}

		folder_host host;
		check(!host.set_root((root / "GAME.EXE").string().c_str()), "a file cannot be the drive");
		check(!host.set_root((root / "missing").string().c_str()), "nor can a folder that is not there");
		check(host.set_root(root.string().c_str()), "a folder can be the drive");

		// The names DOS sees, in the order Windows lists them: by the host's
		// name, ignoring case, after the folder itself and its parent.
		const auto names = [&](const char* pattern, uint8_t attributes)
		{
			return search_names(host, pattern, attributes);
		};
		const char* all_files =
			"A.B FILE.TXT FILE1.TXT GAME.EXE LONGFI~1.TEX LONGFI~2.TEX MIXED.DAT MYFILE~1.TXT NOEXT README.TXT";
		check_text(names("C:\\*.*", 0x10),
		           ". .. A.B FILE.TXT FILE1.TXT GAME.EXE LONGDI~1 LONGFI~1.TEX LONGFI~2.TEX LOWER MIXED.DAT "
		           "MYFILE~1.TXT NOEXT README.TXT SUBDIR",
		           "a search names everything in upper case and 8.3, a long name by its alias");
		check_text(names("C:\\*.*", 0), all_files, "a search for files leaves the directories out");
		check_text(names("C:\\*", 0), all_files, "* is every name");
		check_text(names("C:\\????????.???", 0), all_files, "so is ????????.???");
		check_text(names("C:\\*.TXT", 0), "FILE.TXT FILE1.TXT MYFILE~1.TXT README.TXT", "*.TXT is the extension");
		check_text(names("C:\\FILE?.TXT", 0), "FILE.TXT FILE1.TXT", "a ? matches one character or none at its end");
		check_text(names("C:\\*.", 0), "NOEXT", "*. is the names with no extension");
		check_text(names("C:\\*.", 0x10), ". .. LONGDI~1 LOWER NOEXT SUBDIR", "which a directory can be too");
		check_text(names("C:\\G*.*", 0), "GAME.EXE", "a name can start a pattern");
		check_text(names("C:\\*.TEXT", 0), "LONGFI~1.TEX LONGFI~2.TEX", "a pattern matches a long name as well");
		check_text(names("C:\\GAME.EXE", 0), "GAME.EXE", "a search for one name finds it");
		check_text(names("C:\\readme.txt", 0), "README.TXT", "whatever case either is in");
		check_text(names("C:\\NOPE.*", 0), "", "a search that matches nothing finds nothing");
		check_text(names("C:\\SUBDIR", 0x10), "SUBDIR", "a search can find a directory");
		check_text(names("C:\\SUBDIR", 0), "", "but not when it asks for files");
		check_text(names("C:\\SUBDIR\\*.*", 0x10), ". .. INNER.TXT", "a subdirectory lists itself and its parent");
		check_text(names("C:\\LOWER\\*.*", 0), "DEEP.TXT", "a directory is searched whatever its case");
		check_text(names("C:\\LONGDI~1\\*.*", 0), "X.TXT", "and by its alias");

		host_file_info info;
		check(host.file_info("C:\\GAME.EXE", info) && strcmp(info.name, "GAME.EXE") == 0 && info.size == 2 &&
		          !info.directory && info.attributes == 0x20,
		      "a file's name, size and attributes; a new one is marked for archiving");
		check(host.file_info("C:\\README.TXT", info) && strcmp(info.name, "README.TXT") == 0 && info.size == 7,
		      "a file is found whatever its case");
		check(host.file_info("C:\\SUBDIR", info) && info.directory && info.attributes == 0x10 &&
		          strcmp(info.name, "SUBDIR") == 0,
		      "a directory's information");
		check(host.file_info("C:\\LONGFI~2.TEX", info) && strcmp(info.name, "LONGFI~2.TEX") == 0 && info.size == 7,
		      "a long name is found by its alias");
		check(host.file_info("C:\\LONGFILENAME.TEXT", info) && strcmp(info.name, "LONGFI~1.TEX") == 0 && info.size == 5,
		      "and by itself, which DOS then knows by the alias");
		check(host.file_info("C:\\LONG DIRECTORY\\X.TXT", info) && host.file_info("C:\\LONGDI~1\\X.TXT", info) &&
		          strcmp(info.name, "X.TXT") == 0,
		      "a long directory is reached either way");
		check(host.file_info("C:/SUBDIR/INNER.TXT", info) && host.file_info("\\SUBDIR\\INNER.TXT", info),
		      "a path can use either slash and leave the drive out");
		check(!host.file_info("C:\\..\\OUTSIDE.TXT", info) &&
		          host.file_open("C:\\SUBDIR\\..\\..\\OUTSIDE.TXT", host_open_read) < 0,
		      "nothing outside the folder can be reached");
		check(host.directory_exists("C:\\") && host.directory_exists("C:\\LOWER") &&
		          host.directory_exists("C:\\LONGDI~1") && !host.directory_exists("C:\\GAME.EXE") &&
		          !host.directory_exists("C:\\NOPE"),
		      "which directories exist");

		char host_path[1024] = {};
		check(host.to_host_path("C:\\LOWER\\DEEP.TXT", host_path, int(sizeof(host_path))) &&
		          fs::equivalent(host_path, root / "lower" / "deep.txt", error),
		      "a DOS path is the host's file, whatever its case");
		check(host.to_host_path("C:\\LONGFI~2.TEX", host_path, int(sizeof(host_path))) &&
		          fs::equivalent(host_path, root / "longfilename2.text", error),
		      "an alias is the long name's file");
		check(!host.to_host_path("C:\\..\\OUTSIDE.TXT", host_path, int(sizeof(host_path))),
		      "and a path out of the folder has no host path");

		{
			const int alias = host.file_open("C:\\LONGFI~2.TEX", host_open_read);
			uint8_t text[16] = {};
			check(alias >= 0 && host.file_read(alias, text, 16) == 7 && memcmp(text, "second!", 7) == 0,
			      "a long name is opened by its alias");
			host.file_close(alias);
		}

		// Reading, writing, seeking and cutting a file short.
		{
			const int created = host.file_create("C:\\NEW.DAT", 0);
			check(created >= 0, "a file is created");
			check_equal(uint32_t(host.file_write(created, reinterpret_cast<const uint8_t*>("hello world"), 11)), 11,
			            "a file is written");
			check_equal(uint32_t(host.file_seek(created, 0, 2)), 11, "a seek to the end is its length");
			check_equal(uint32_t(host.file_seek(created, 5, 0)), 5, "a seek from the start");
			check(host.file_truncate(created), "a file is cut short at its position");
			host.file_close(created);
			check(host.file_info("C:\\NEW.DAT", info) && info.size == 5, "and stays that length");
			check(host_entry_spelt(root, "NEW.DAT"), "a file is made with the name DOS gave it");

			// LINK makes its map file and then opens it again; a handle writes
			// what another one reads, and the file can go while both are open.
			const int writer = host.file_open("C:\\NEW.DAT", host_open_read_write);
			const int reader = host.file_open("C:\\NEW.DAT", host_open_read);
			check(writer >= 0 && reader >= 0, "a file can be open twice");
			host.file_seek(writer, 0, 2);
			host.file_write(writer, reinterpret_cast<const uint8_t*>("!"), 1);
			uint8_t text[16] = {};
			check(host.file_read(reader, text, 16) == 6 && memcmp(text, "hello!", 6) == 0,
			      "what one handle writes the other reads");
			check(host.file_delete("C:\\NEW.DAT"), "a file another handle has open can be deleted");
			host.file_seek(reader, 0, 0);
			check(host.file_read(reader, text, 16) == 6, "and the handle still reads it");
			host.file_close(writer);
			host.file_close(reader);
			check(!host.file_info("C:\\NEW.DAT", info), "until it is closed");

			const int renamed = host.file_create("C:\\REN.DAT", 0);
			check(host.file_rename("C:\\REN.DAT", "C:\\RENAMED.DAT"), "a file another handle has open can be renamed");
			host.file_close(renamed);
			check(host.file_info("C:\\RENAMED.DAT", info) && !host.file_info("C:\\REN.DAT", info),
			      "and is found by its new name");
			check(!host.file_rename("C:\\RENAMED.DAT", "C:\\GAME.EXE") && host.file_info("C:\\RENAMED.DAT", info) &&
			          host.file_info("C:\\GAME.EXE", info) && info.size == 2,
			      "a file is not renamed over another");
			check(host.file_rename("C:\\RENAMED.DAT", "C:\\SUBDIR\\MOVED.DAT") &&
			          host.file_info("C:\\SUBDIR\\MOVED.DAT", info),
			      "a rename can move a file to another directory");
			check(host.file_rename("C:\\SUBDIR", "C:\\SUBDIR2") && host.directory_exists("C:\\SUBDIR2") &&
			          host.file_rename("C:\\SUBDIR2", "C:\\SUBDIR"),
			      "a directory can be renamed");

			const int again = host.file_create("C:\\LOWER\\DEEP.TXT", 0);
			host.file_close(again);
			check(again >= 0 && host_entries_named(root / "lower", "DEEP.TXT") == 1 &&
			          host.file_info("C:\\LOWER\\DEEP.TXT", info) && info.size == 0,
			      "a file made again replaces the one DOS knows by that name, whatever its case");
		}

		// Attributes: read-only on every system, hidden, system and archive
		// where the system keeps them.
		{
			check(host.file_set_attributes("C:\\GAME.EXE", 0x01) && host.file_info("C:\\GAME.EXE", info) &&
			          info.attributes == 0x01,
			      "a file is made read-only");
			const int read_only = host.file_open("C:\\GAME.EXE", host_open_read_write);
			check(read_only >= 0, "a read-only file asked for with write access is opened to read");
			check(host.file_write(read_only, reinterpret_cast<const uint8_t*>("x"), 1) < 0, "and cannot be written");
			host.file_close(read_only);
			check(host.file_create("C:\\GAME.EXE", 0) < 0, "a read-only file is not made again");
			check(!host.file_delete("C:\\GAME.EXE") && host.file_info("C:\\GAME.EXE", info), "nor deleted");
			for (const uint8_t attributes : {uint8_t(0x02), uint8_t(0x04), uint8_t(0x06), uint8_t(0x20), uint8_t(0)})
			{
				check(host.file_set_attributes("C:\\GAME.EXE", attributes) && host.file_info("C:\\GAME.EXE", info),
				      "a file's attributes are set");
				check_equal(info.attributes, attributes, "and read back");
			}
			check(host.file_set_attributes("C:\\SUBDIR", 0x02) && host.file_info("C:\\SUBDIR", info) &&
			          info.attributes == 0x12 && host.file_set_attributes("C:\\SUBDIR", 0) &&
			          host.file_info("C:\\SUBDIR", info) && info.attributes == 0x10,
			      "a directory can be hidden, and stays a directory");
			check(host.make_directory("C:\\LOCKED") && host.file_set_attributes("C:\\LOCKED", 0x01) &&
			          host.file_info("C:\\LOCKED", info) && info.attributes == 0x11,
			      "a directory is made read-only");
			const int inside = host.file_create("C:\\LOCKED\\NEW.TXT", 0);
			host.file_close(inside);
			check(inside >= 0 && host.file_delete("C:\\LOCKED\\NEW.TXT"),
			      "a read-only directory still takes new files and gives them up, as on Windows");
			check(!host.remove_directory("C:\\LOCKED") && host.directory_exists("C:\\LOCKED"), "but is not removed");
			check(host.file_set_attributes("C:\\LOCKED", 0) && host.remove_directory("C:\\LOCKED"),
			      "until it is read-only no more");
			const int hidden = host.file_create("C:\\HIDDEN.DAT", 0);
			host.file_close(hidden);
			check(host.file_set_attributes("C:\\HIDDEN.DAT", 0x02) &&
			          search_names(host, "C:\\HIDDEN.DAT", 0) == "HIDDEN.DAT",
			      "a hidden file is listed whatever a search asks for, as Windows lists it");
			const int hs = host.file_create("C:\\HIDSYS.DAT", 0x06);
			host.file_close(hs);
			check(hs >= 0 && host.file_info("C:\\HIDSYS.DAT", info) && (info.attributes & 0x06) == 0x06,
			      "file_create honours hidden and system attributes");
			check_text(names("C:\\****************.NOMATCH", 0), "",
			           "repeated wildcards finish without backtracking blowup");
		}

		// A copy keeps the date, as COPY does.
		{
			const fs::path game = root / "GAME.EXE";
			fs::last_write_time(game, fs::last_write_time(game, error) - std::chrono::hours(24 * 40), error);
			host_file_info original;
			host_file_info copy;
			check(host.file_copy("C:\\GAME.EXE", "C:\\COPY.EXE") && host.file_info("C:\\GAME.EXE", original) &&
			          host.file_info("C:\\COPY.EXE", copy) && copy.size == original.size &&
			          copy.dos_date == original.dos_date && copy.dos_time == original.dos_time,
			      "a copy keeps the date");
			check(host.file_copy("C:\\README.TXT", "C:\\COPY.EXE") && host.file_info("C:\\COPY.EXE", copy) &&
			          copy.size == 7,
			      "a copy replaces a file of its name");
			check(host.file_set_attributes("C:\\COPY.EXE", 0x01) && !host.file_copy("C:\\GAME.EXE", "C:\\COPY.EXE") &&
			          host.file_info("C:\\COPY.EXE", copy) && copy.size == 7 &&
			          host.file_set_attributes("C:\\COPY.EXE", 0x20),
			      "but not a read-only one");
			check(host.file_set_attributes("C:\\README.TXT", 0x06) &&
			          host.file_copy("C:\\README.TXT", "C:\\COPY2.TXT") && host.file_info("C:\\COPY2.TXT", copy) &&
			          copy.attributes == 0x26 && host.file_set_attributes("C:\\README.TXT", 0x20),
			      "a copy has the attributes of what it copied, and is marked for archiving");
			check(!host.file_copy("C:\\NOPE.TXT", "C:\\NOPE2.TXT"), "a file that is not there is not copied");
		}

		// Local time: the clock, and the date a file is given.
		{
			int year = 0, month = 0, day = 0, weekday = 0, hour = 0, minute = 0, second = 0, hundredths = 0;
			host.clock(year, month, day, weekday, hour, minute, second, hundredths);
			check(year >= 2024 && month >= 1 && month <= 12 && day >= 1 && day <= 31 && weekday >= 0 && weekday <= 6 &&
			          hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59 && second >= 0 && second <= 59 &&
			          hundredths >= 0 && hundredths <= 99,
			      "the clock is a time of day");
			const int made = host.file_create("C:\\NOW.DAT", 0);
			host.file_close(made);
			check(host.file_info("C:\\NOW.DAT", info), "a file made now has information");
			const int clock_seconds = hour * 3600 + minute * 60 + second;
			const int file_seconds = (info.dos_time >> 11) * 3600 + ((info.dos_time >> 5) & 63) * 60 +
			                         (info.dos_time & 31) * 2;
			check(info.dos_date == uint16_t(((year - 1980) << 9) | (month << 5) | day) &&
			          std::abs(file_seconds - clock_seconds) <= 4,
			      "and is dated by the local clock");
		}

		// Directories, and how many searches can be open at once.
		{
			check(host.make_directory("C:\\NEWDIR") && host.directory_exists("C:\\NEWDIR") &&
			          host_entry_spelt(root, "NEWDIR"),
			      "a directory is made, with the name DOS gave it");
			check(!host.make_directory("C:\\NEWDIR") && !host.make_directory("C:\\LOWER"),
			      "but not over one that is there, whatever its case");
			check(host.remove_directory("C:\\NEWDIR") && !host.directory_exists("C:\\NEWDIR"),
			      "a directory is removed");
			check(!host.remove_directory("C:\\SUBDIR"), "but not while it holds files");
			check(host.free_space() > 0, "the drive has free space");

			int searches[dos_max_searches] = {};
			bool all = true;
			for (int& search : searches)
			{
				search = host.find_first("C:\\*.*", 0, info);
				all = all && search >= 0;
			}
			check(all, "as many searches can be open as DOS keeps");
			for (const int search : searches) host.find_close(search);
		}
	}

	// The processor models: the 8086 ones stop at an instruction an 8088
	// does not have, and behave like an 8086 where it differs.
	void test_cpu_models()
	{
		{
			machine m;
			m.set_cpu_model(cpu_model::i8086_strict);
			const uint8_t pusha[] = {0x60};
			load_code(m, pusha, sizeof(pusha));
			step(m, 1);
			check(m.faulted() && strstr(m.error(), "60h") != nullptr, "an 8086 stops at PUSHA");
		}
		{
			machine m;
			m.set_cpu_model(cpu_model::i8086_strict);
			const uint8_t escape[] = {0xd9, 0xe8}; // fld1
			load_code(m, escape, sizeof(escape));
			step(m, 1);
			check(m.faulted(), "the strict model stops at a coprocessor instruction");
		}
		{
			machine m;
			m.set_cpu_model(cpu_model::i8086);
			const uint8_t escape[] = {0xd9, 0xe8, 0x90};
			load_code(m, escape, sizeof(escape));
			step(m, 2);
			check(!m.faulted(), "a plain 8086 executes an escape as a no-op");
		}
		for (const cpu_model model : {cpu_model::i8086, cpu_model::i386})
		{
			machine m;
			m.set_cpu_model(model);
			// push sp / pop ax / mov cl,21h / mov bx,1 / shl bx,cl
			const uint8_t code[] = {0x54, 0x58, 0xb1, 0x21, 0xbb, 0x01, 0x00, 0xd3, 0xe3};
			load_code(m, code, sizeof(code));
			step(m, 5);
			const cpu_state& c = m.state().cpu;
			const bool is_8086 = model == cpu_model::i8086;
			check_equal(c.ax(), is_8086 ? 0xfffc : 0xfffe,
			            is_8086 ? "an 8086 pushes SP after the decrement" : "a 386 pushes SP as it was");
			check_equal(c.bx(), is_8086 ? 0 : 2, is_8086 ? "an 8086 shifts by all of CL" : "a 386 shifts by CL mod 32");
			check(!m.faulted(), "neither stops");
		}
	}

	// An image in memory that holds only the sectors written; the rest read
	// as zeros, so a test disk can be gigabytes.
	class sector_map final : public disk_sink, public disk_source
	{
	public:
		bool size(uint64_t bytes) override
		{
			length = bytes;
			sectors.clear();
			return true;
		}

		bool write(uint64_t offset, const uint8_t* data, size_t count) override
		{
			if (offset + count > length) return false;
			for (size_t done = 0; done < count;)
			{
				const uint64_t at = offset + done;
				const size_t within = size_t(at % disk_sector_size);
				const size_t part = std::min<size_t>(count - done, disk_sector_size - within);
				std::vector<uint8_t>& block = sectors[at / disk_sector_size];
				block.resize(disk_sector_size);
				memcpy(block.data() + within, data + done, part);
				done += part;
			}
			return true;
		}

		bool read(uint64_t offset, uint8_t* data, size_t count) override
		{
			if (offset + count > length) return false;
			for (size_t done = 0; done < count;)
			{
				const uint64_t at = offset + done;
				const size_t within = size_t(at % disk_sector_size);
				const size_t part = std::min<size_t>(count - done, disk_sector_size - within);
				const auto found = sectors.find(at / disk_sector_size);
				if (found == sectors.end()) memset(data + done, 0, part);
				else memcpy(data + done, found->second.data() + within, part);
				done += part;
			}
			return true;
		}

		std::vector<uint8_t> sector(uint64_t number)
		{
			std::vector<uint8_t> data(disk_sector_size);
			read(number * disk_sector_size, data.data(), data.size());
			return data;
		}

	private:
		uint64_t length = 0;
		std::map<uint64_t, std::vector<uint8_t>> sectors;
	};

	uint32_t le32(const uint8_t* p)
	{
		return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
	}

	disk_file test_file(const char* name, size_t size, bool system)
	{
		disk_file file;
		file.name = name;
		file.system = system;
		for (size_t i = 0; i < size; ++i) file.data.push_back(uint8_t(i * 7 + size));
		return file;
	}

	// dimg's images: a floppy and hard disks laid out as DOS 4.0's FORMAT and
	// FDISK lay them out, and the reader that finds the files again.
	void test_disk_images()
	{
		uint8_t boot[disk_sector_size] = {0xeb, 0x3c, 0x90, 'M', 'S', 'D', 'O', 'S', '4', '.', '0'};
		boot[510] = 0x55;
		boot[511] = 0xaa;
		uint8_t master[disk_sector_size] = {0xfa, 0x33, 0xc0};
		master[510] = 0x55;
		master[511] = 0xaa;
		const std::vector<disk_file> files = {
			test_file("bin\\io.sys", 3000, true),   test_file("msdos.sys", 1500, true),
			test_file("command.com", 25000, false), test_file("empty.txt", 0, false),
			test_file("readme.long", 600, false),
		};
		disk_stamp stamp;
		stamp.date = 8 << 9 | 6 << 5 | 15; // 1988-06-15
		stamp.time = 12 << 11 | 34 << 5 | 28;
		stamp.serial = 0x12345678;

		{
			uint8_t name[11];
			disk_name_83("dir\\verylongname.text", name);
			check(memcmp(name, "VERYLONGTEX", 11) == 0, "an 8.3 name is cut to eight and three, upper case");
			disk_name_83("a.b.c", name);
			check(memcmp(name, "A.B     C  ", 11) == 0, "an 8.3 name's extension follows the last dot");
		}

		// A 360 KB floppy: IO.SYS and MSDOS.SYS first, then the label.
		std::vector<uint8_t> floppy;
		disk_report report;
		std::string error;
		check(disk_build_floppy(360, boot, files, "test disk", stamp, floppy, report, error),
		      "a 360 KB floppy is built");
		check_equal(uint32_t(floppy.size()), 368640, "a 360 KB floppy is 720 sectors");
		check(floppy[13] == 2 && floppy[17] == 112 && floppy[21] == 0xfd && floppy[22] == 2 && floppy[24] == 9,
		      "a 360 KB floppy's parameter block");
		check(memcmp(&floppy[43], "TEST DISK  ", 11) == 0 && memcmp(&floppy[54], "FAT12   ", 8) == 0,
		      "the boot sector names the label and FAT12");
		check_equal(le32(&floppy[39]), 0x12345678, "a floppy's serial number is the stamp's");
		const uint8_t* root = &floppy[5 * disk_sector_size];
		check(memcmp(root, "IO      SYS", 11) == 0 && root[11] == 0x07 && root[26] == 2,
		      "IO.SYS is first, a system file at cluster 2");
		check(memcmp(root + 32, "MSDOS   SYS", 11) == 0 && root[43] == 0x07 && root[58] == 5, "MSDOS.SYS follows it");
		check(memcmp(root + 64, "TEST DISK  ", 11) == 0 && root[75] == 0x08, "the label is third");
		check_equal(uint32_t(root[86] | root[87] << 8), stamp.time, "the label is dated");
		check(memcmp(root + 128, "EMPTY   TXT", 11) == 0 && root[154] == 0 && le32(root + 156) == 0,
		      "an empty file has an entry and no cluster");
		const uint8_t* fat = &floppy[disk_sector_size];
		check(fat[0] == 0xfd && fat[1] == 0xff && fat[2] == 0xff && fat[3] == 0x03 &&
		          (fat[6] | (fat[7] & 0x0f) << 8) == 0xfff,
		      "the FAT holds the media byte and IO.SYS's chain");
		check(memcmp(fat, &floppy[3 * disk_sector_size], 2 * disk_sector_size) == 0, "both FATs match");
		check_equal(report.volumes[0].free_clusters, 354 - 31, "the floppy's free clusters");

		// Read it back, with a subdirectory added by hand: SUB at cluster 33
		// holding INNER.TXT at 34 and a deleted entry.
		const auto cluster_at = [](uint32_t cluster)
		{
			return size_t(12 + (cluster - 2) * 2) * disk_sector_size;
		};
		const auto set_fat12 = [&](uint32_t cluster, uint32_t value)
		{
			uint8_t* p = &floppy[disk_sector_size + cluster + cluster / 2];
			if (cluster & 1)
			{
				p[0] = uint8_t((p[0] & 0x0f) | (value & 0x0f) << 4);
				p[1] = uint8_t(value >> 4);
			}
			else
			{
				p[0] = uint8_t(value);
				p[1] = uint8_t((p[1] & 0xf0) | (value >> 8 & 0x0f));
			}
		};
		uint8_t* sub = &floppy[5 * disk_sector_size + 6 * 32];
		// NOLINTBEGIN(bugprone-not-null-terminated-result): a directory entry's name is 11 bytes, unterminated
		memcpy(sub, "SUB        ", 11);
		sub[11] = 0x10;
		sub[26] = 33;
		uint8_t* listing = &floppy[cluster_at(33)];
		memcpy(listing, ".          ", 11);
		listing[11] = 0x10;
		listing[26] = 33;
		memcpy(listing + 32, "..         ", 11);
		listing[43] = 0x10;
		// clang-format off
		memcpy(listing + 64, "\xe5" "DELETEDTXT", 11);
		// clang-format on
		memcpy(listing + 96, "INNER   TXT", 11);
		// NOLINTEND(bugprone-not-null-terminated-result)
		listing[96 + 11] = 0x20;
		listing[96 + 26] = 34;
		listing[96 + 28] = 5;
		memcpy(&floppy[cluster_at(34)], "hello", 5);
		set_fat12(33, 0xfff);
		set_fat12(34, 0xfff);

		sector_map image;
		image.size(floppy.size());
		image.write(0, floppy.data(), floppy.size());
		std::vector<disk_volume> volumes;
		check(disk_volumes(image, volumes, error) && volumes.size() == 1, "a floppy is one volume");
		check(volumes[0].drive == 'A', "a floppy is A:");
		check(volumes[0].formatted && !volumes[0].fat16 && volumes[0].type == 0 && volumes[0].label == "TEST DISK" &&
		          volumes[0].clusters == 354 && volumes[0].free_clusters == 354 - 33,
		      "the floppy's volume, label and free space are found");
		std::vector<disk_entry> entries;
		check(disk_list(image, volumes[0], entries, error), "the floppy is listed");
		std::string paths;
		for (const disk_entry& e : entries) paths += e.path + (e.attributes & 0x10 ? "/ " : " ");
		check(paths == "\\IO.SYS \\MSDOS.SYS \\COMMAND.COM \\EMPTY.TXT \\README.LON \\SUB/ \\SUB\\INNER.TXT ",
		      "the listing names every file and directory, and no label or deleted entry");
		check(entries[2].size == 25000 && entries[2].date == stamp.date && entries[2].time == stamp.time,
		      "an entry's size and date are listed");
		std::vector<uint8_t> data;
		check(disk_read_file(image, volumes[0], "\\command.com", data, error) && data == files[2].data,
		      "a file is read back whole");
		check(disk_read_file(image, volumes[0], "sub/inner.txt", data, error) && data.size() == 5 &&
		          memcmp(data.data(), "hello", 5) == 0,
		      "a file in a subdirectory is read back");
		check(disk_read_file(image, volumes[0], "EMPTY.TXT", data, error) && data.empty(),
		      "an empty file reads as nothing");
		check(!disk_read_file(image, volumes[0], "\\deleted.txt", data, error), "a deleted file is not found");
		check(!disk_read_file(image, volumes[0], "\\sub", data, error) && error.contains("directory"),
		      "a directory is not read as a file");

		// A damaged image: a second entry for SUB is listed but SUB is walked
		// once, and a directory whose clusters loop is an error, not an endless read.
		uint8_t* twin = &floppy[5 * disk_sector_size + 7 * 32];
		memcpy(twin, sub, 32);
		// NOLINTNEXTLINE(bugprone-not-null-terminated-result): a directory entry's name is 11 bytes, unterminated
		memcpy(twin, "TWIN       ", 11);
		image.write(0, floppy.data(), floppy.size());
		check(disk_list(image, volumes[0], entries, error) && entries.size() == 8 && entries[7].path == "\\TWIN",
		      "a directory two entries share is listed once");
		set_fat12(33, 33);
		image.write(0, floppy.data(), floppy.size());
		check(!disk_list(image, volumes[0], entries, error) && error.contains("broken"),
		      "a directory whose clusters loop is an error");
		check(!disk_read_file(image, volumes[0], "sub/inner.txt", data, error), "nor is a file read through one");

		std::vector<disk_file> too_many;
		too_many.reserve(120);
		for (int i = 0; i < 120; ++i) too_many.push_back(test_file(("f" + std::to_string(i)).c_str(), 1, false));
		check(!disk_build_floppy(360, boot, too_many, "", stamp, floppy, report, error) &&
		          error.contains("root directory"),
		      "a 360 KB floppy's root directory holds 112 entries");
		check(!disk_build_floppy(360, boot, {test_file("big", 400000, false)}, "", stamp, floppy, report, error) &&
		          error.contains("full"),
		      "a file bigger than the floppy is refused");

		// A 20 MB disk with 5 MB partitions: C: and three logical drives, all
		// FAT12, on 16 heads and 63 sectors a track.
		disk_layout layout;
		layout.megabytes = 20;
		layout.partition_megabytes = 5;
		check(disk_build_hard_disk(layout, master, boot, files, "dos4z", stamp, image, report, error),
		      "a 20 MB hard disk is built");
		check(report.cylinders == 40 && report.heads == 16 && report.sectors_per_track == 63 && report.sectors == 40320,
		      "the disk is whole cylinders");
		check(report.volumes.size() == 4 && report.volumes[0].start == 63 && report.volumes[0].sectors == 10017 &&
		          report.volumes[0].type == 0x01 && report.volumes[0].sectors_per_cluster == 8,
		      "C: is a cylinder-aligned FAT12 partition");
		std::vector<uint8_t> mbr = image.sector(0);
		check(mbr[0] == 0xfa && mbr[510] == 0x55, "the master boot record keeps its code");
		check(mbr[0x1be] == 0x80 && mbr[0x1bf] == 1 && mbr[0x1c0] == 1 && mbr[0x1c1] == 0 && mbr[0x1c2] == 0x01 &&
		          le32(&mbr[0x1c6]) == 63 && le32(&mbr[0x1ca]) == 10017,
		      "C: is active, at head 1 of cylinder 0");
		check(mbr[0x1d2] == 0x05 && le32(&mbr[0x1d6]) == 10080 && le32(&mbr[0x1da]) == 30240,
		      "the extended partition holds the rest of the disk");
		std::vector<uint8_t> ebr = image.sector(10080);
		check(ebr[0x1c2] == 0x01 && le32(&ebr[0x1c6]) == 63 && le32(&ebr[0x1ca]) == 10017 && ebr[0x1d2] == 0x05 &&
		          le32(&ebr[0x1d6]) == 10080 && le32(&ebr[0x1da]) == 10080,
		      "D:'s EBR places D: and links the next EBR, relative to the extended partition");
		check(image.sector(30240)[0x1d2] == 0, "the last EBR links nothing");
		std::vector<uint8_t> c_boot = image.sector(63);
		check(le32(&c_boot[28]) == 63 && c_boot[36] == 0x80 && le32(&c_boot[39]) == 0x12345678 + 63 &&
		          c_boot[21] == 0xf8 && memcmp(&c_boot[43], "DOS4Z      FAT12   ", 19) == 0,
		      "C:'s boot sector counts the sectors before it and is drive 80h");

		check(disk_volumes(image, volumes, error) && volumes.size() == 4, "the reader finds all four volumes");
		check(volumes[0].label == "DOS4Z" && volumes[1].label == "DRIVE D" && volumes[3].label == "DRIVE F" &&
		          volumes[3].start == 30303 && volumes[3].type == 0x01,
		      "the logical drives follow the EBR chain in order");
		check(disk_read_file(image, volumes[0], "\\IO.SYS", data, error) && data == files[0].data, "C: holds IO.SYS");
		check(disk_list(image, volumes[2], entries, error) && entries.empty(), "a logical drive is empty");
		check(volumes[0].drive == 'C' && volumes[3].drive == 'F' && report.volumes[3].drive == 'F',
		      "the volumes are C: to F:");

		// DOS letters each partition of a DOS type, formatted or not, and no
		// other: with C:'s made Linux's and E:'s boot sector wiped, D: is C:
		// and E: is an unformatted D:.
		std::vector<uint8_t> changed = image.sector(0);
		changed[0x1c2] = 0x83;
		image.write(0, changed.data(), disk_sector_size);
		const uint8_t blank[disk_sector_size] = {};
		image.write(volumes[2].start * disk_sector_size, blank, disk_sector_size);
		check(disk_volumes(image, volumes, error) && volumes.size() == 4 && volumes[0].drive == 0 &&
		          volumes[1].drive == 'C' && !volumes[2].formatted && volumes[2].drive == 'D' &&
		          volumes[3].drive == 'E',
		      "only DOS partition types are lettered, formatted or not");

		// An EBR that links back to itself ends the chain rather than giving
		// the same volume another letter.
		changed = image.sector(10080 + 10080);
		changed[0x1d6] = 0;
		changed[0x1d7] = 0;
		changed[0x1d8] = 0;
		changed[0x1d9] = 0;
		image.write(uint64_t(10080 + 10080) * disk_sector_size, changed.data(), disk_sector_size);
		check(disk_volumes(image, volumes, error) && volumes.size() == 3, "a link back up the chain ends it");

		// Non-zero bytes left in master_boot's partition table slots are
		// cleared rather than turning into phantom partitions.
		uint8_t dirty_master[disk_sector_size];
		std::memset(dirty_master, 0x20, sizeof(dirty_master));
		dirty_master[0] = 0xfa;
		dirty_master[510] = 0x55;
		dirty_master[511] = 0xaa;
		layout.megabytes = 20;
		layout.partition_megabytes = 20;
		layout.lba_types = false;
		check(disk_build_hard_disk(layout, dirty_master, boot, {}, "CLEAN", stamp, image, report, error) &&
		          disk_volumes(image, volumes, error) && volumes.size() == 1 && volumes[0].drive == 'C',
		      "disk_build_hard_disk clears unused MBR partition entries");
		layout.heads = 300;
		check(!disk_build_hard_disk(layout, master, boot, {}, "", stamp, image, report, error),
		      "disk_build_hard_disk refuses heads above 255");
		layout.heads = 0;

		// FAT16 partition types: 04h up to 32 MB, 06h beyond, 0Eh and 0Fh with LBA.
		layout.megabytes = 40;
		layout.partition_megabytes = 20;
		layout.lba_types = true;
		check(disk_build_hard_disk(layout, master, boot, {}, "", stamp, image, report, error) &&
		          report.volumes.size() == 3 && report.volumes[0].type == 0x0e && report.volumes[1].type == 0x0e &&
		          report.volumes[2].type == 0x01 && report.volumes[0].sectors_per_cluster == 4 &&
		          report.volumes[0].fat16,
		      "LBA types: FAT16 partitions are 0Eh, a small one is still 01h");
		check(image.sector(0)[0x1d2] == 0x0f, "the extended partition is 0Fh with LBA");
		check(disk_volumes(image, volumes, error) && volumes.size() == 3 && volumes[0].fat16 && !volumes[2].fat16,
		      "the reader tells FAT16 from FAT12 by the cluster count");
		layout.lba_types = false;
		check(disk_build_hard_disk(layout, master, boot, {}, "", stamp, image, report, error) &&
		          report.volumes[0].type == 0x04,
		      "a FAT16 partition under 32 MB is 04h");
		layout.megabytes = 64;
		layout.partition_megabytes = 64;
		check(disk_build_hard_disk(layout, master, boot, {}, "", stamp, image, report, error) &&
		          report.volumes.size() == 1 && report.volumes[0].type == 0x06 && report.volumes[0].sectors == 130977,
		      "a partition over 32 MB is 06h");

		// 8.5 GB: 255 heads, and partitions past cylinder 1023 get the
		// largest CHS address.
		layout.megabytes = 8500;
		layout.partition_megabytes = 2047;
		layout.lba_types = true;
		check(disk_build_hard_disk(layout, master, boot, {}, "", stamp, image, report, error) && report.heads == 255 &&
		          report.cylinders == 1083 && report.volumes.size() == 5 &&
		          report.volumes[0].sectors_per_cluster == 64 && report.volumes[4].sectors_per_cluster == 16,
		      "an 8.5 GB disk is five volumes, the first with 32 KB clusters");
		std::vector<uint8_t> last = image.sector(report.volumes[4].start - 63);
		check(last[0x1bf] == 0xfe && last[0x1c0] == 0xff && last[0x1c1] == 0xff,
		      "a partition beyond cylinder 1023 has the largest CHS address");
		check(disk_volumes(image, volumes, error) && volumes.size() == 5 && volumes[4].label == "DRIVE G",
		      "the reader follows the chain past cylinder 1023");
		layout.megabytes = 15;
		layout.heads = 255;
		check(!disk_build_hard_disk(layout, master, boot, {}, "", stamp, image, report, error),
		      "a disk under two cylinders is refused");
	}

	// A drive in memory for boot mode.
	class ram_drive final : public block_device
	{
	public:
		std::vector<uint8_t> bytes;

		explicit ram_drive(size_t sectors) : bytes(sectors * 512) {}

		uint64_t sectors() override { return bytes.size() / 512; }

		bool read(uint64_t lba, uint8_t* data, uint32_t count) override
		{
			if ((lba + count) * 512 > bytes.size()) return false;
			memcpy(data, &bytes[size_t(lba) * 512], size_t(count) * 512);
			return true;
		}

		bool write(uint64_t lba, const uint8_t* data, uint32_t count) override
		{
			if ((lba + count) * 512 > bytes.size()) return false;
			memcpy(&bytes[size_t(lba) * 512], data, size_t(count) * 512);
			return true;
		}
	};

	// Boot mode: the machine loads a boot sector and runs it on the BIOS, with
	// no DOS of its own.
	void test_boot_mode()
	{
		// Prints 'B', reads sector 2 by CHS and prints its first byte, asks
		// for the LBA calls and prints BH (AAh if they are there), reads LBA 3
		// through the packet at 7C80h and prints its first byte, then halts.
		const uint8_t program[] = {
			0x31, 0xc0, 0x8e, 0xd8, 0x8e, 0xc0,       // xor ax,ax / mov ds,ax / mov es,ax
			0xb8, 0x42, 0x0e, 0xcd, 0x10,             // mov ax,0E42h / int 10h
			0xb8, 0x01, 0x02, 0xbb, 0x00, 0x06,       // mov ax,0201h / mov bx,0600h
			0xb9, 0x02, 0x00, 0xb6, 0x00, 0xcd, 0x13, // mov cx,2 / mov dh,0 / int 13h
			0xa0, 0x00, 0x06, 0xb4, 0x0e, 0xcd, 0x10, // mov al,[0600h] / mov ah,0Eh / int 10h
			0xb4, 0x41, 0xbb, 0xaa, 0x55, 0xcd, 0x13, // mov ah,41h / mov bx,55AAh / int 13h
			0x88, 0xf8, 0xb4, 0x0e, 0xcd, 0x10,       // mov al,bh / mov ah,0Eh / int 10h
			0xbe, 0x80, 0x7c, 0xb4, 0x42, 0xcd, 0x13, // mov si,7C80h / mov ah,42h / int 13h
			0xa0, 0x00, 0x08, 0xb4, 0x0e, 0xcd, 0x10, // mov al,[0800h] / mov ah,0Eh / int 10h
			0xf4, 0xeb, 0xfd,                         // hlt / jmp $-1
		};
		const uint8_t packet[16] = {0x10, 0, 1, 0, 0x00, 0x08, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0};
		const auto make_disk = [&](ram_drive& disk)
		{
			memcpy(disk.bytes.data(), program, sizeof(program));
			memcpy(&disk.bytes[0x80], packet, sizeof(packet));
			disk.bytes[510] = 0x55;
			disk.bytes[511] = 0xaa;
			disk.bytes[512] = 'C';
			disk.bytes[3 * 512] = 'D';
		};
		const auto run = [](machine& m, ram_host& host, size_t characters)
		{
			for (int i = 0; i < 400 && host.video.size() < characters && !m.faulted(); ++i) m.exec(1000);
		};

		{
			ram_host host;
			ram_drive disk(20 * 16 * 63);
			make_disk(disk);
			machine m;
			m.set_host(&host);
			m.set_cpu_model(cpu_model::i8086);
			check(m.attach_disk(0x80, &disk, {20, 16, 63}, true), "a hard disk is attached");
			check(m.power_on(0x80), "the machine boots from it");
			run(m, host, 4);
			check(host.video == "BC\xaa"
			                    "D",
			      "the boot sector reads by CHS, finds the LBA calls and reads by LBA");
			machine_state& s = m.state();
			check(read16(s, 0, 0x21 * 4) == 0 && read16(s, 0, 0x21 * 4 + 2) == 0 && read16(s, 0, 0x33 * 4 + 2) == 0,
			      "booted, no DOS and no mouse driver are mapped in");
			check(s.memory[0xffffe] == 0xff && memcmp(&s.memory[0xffff5], "10/27/82", 8) == 0,
			      "the ROM is an IBM PC's");
			check(read16(s, 0, 0x1e * 4 + 2) == 0xf000 && s.memory[0xfefc7 + 4] == 9,
			      "INT 1Eh points at the diskette parameters");
			check(read8(s, bda_segment, 0x75) == 1 && (read16(s, bda_segment, 0x10) & 0xc1) == 0x01,
			      "the BIOS counts one hard disk and one floppy drive");

			// mov ah,08h / mov dl,80h / int 13h / hlt
			const uint8_t parameters[] = {0xb4, 0x08, 0xb2, 0x80, 0xcd, 0x13, 0xf4};
			load_code(m, parameters, sizeof(parameters));
			s.pic.master.irr = 0; // no timer tick in the middle of the steps
			step(m, 8);
			check(s.cpu.cx() == 0x133f && s.cpu.dx() == 0x0f01 && !s.cpu.cf(),
			      "AH=08h gives the last cylinder, sector, head and the number of disks");

			// cli / mov ah,00h / mov dl,80h / int 13h / hlt
			const uint8_t interrupts_off[] = {0xfa, 0xb4, 0x00, 0xb2, 0x80, 0xcd, 0x13, 0xf4};
			load_code(m, interrupts_off, sizeof(interrupts_off));
			s.pic.master.irr = 0;
			step(m, 9);
			check(s.cpu.if_() && !s.cpu.cf(), "INT 13h returns with interrupts on, called with them off");

			// mov si,0100h / mov ah,42h / mov dl,80h / int 13h / hlt, with a
			// packet asking for 128 sectors and then for none: EDD's limit is 127.
			const uint8_t read_packet[] = {0xbe, 0x00, 0x01, 0xb4, 0x42, 0xb2, 0x80, 0xcd, 0x13, 0xf4};
			for (const uint8_t count : {uint8_t(128), uint8_t(0)})
			{
				load_code(m, read_packet, sizeof(read_packet));
				const uint8_t big[16] = {0x10, 0, count, 0, 0x00, 0x08, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0};
				memcpy(&s.memory[0x20100], big, sizeof(big));
				s.pic.master.irr = 0;
				step(m, 10);
				check(s.cpu.ah() == 0x01 && s.cpu.cf() && read16(s, 0x2000, 0x102) == 0,
				      count ? "an LBA read of 128 sectors is refused" : "an LBA read of no sectors is refused");
			}

			// jmp far FFFF:0000, which is how FDISK restarts the machine
			const uint8_t restart[] = {0xea, 0x00, 0x00, 0xff, 0xff};
			load_code(m, restart, sizeof(restart));
			s.pic.master.irr = 0;
			step(m, 2);
			check(s.cpu.cs() == 0 && s.cpu.ip == 0x7c00 && s.memory[0x7c00] == 0x31,
			      "a jump to FFFF:0000 starts the machine again from the disk");
		}
		{
			ram_host host;
			ram_drive disk(20 * 16 * 63);
			make_disk(disk);
			machine m;
			m.set_host(&host);
			m.attach_disk(0x80, &disk, {20, 16, 63}, false);
			m.power_on(0x80);
			run(m, host, 4);
			check(host.video == std::string("BCU\0", 4), "with the LBA calls switched off, AH=41h and AH=42h fail");
		}
		{
			ram_host host;
			ram_drive disk(20 * 16 * 63);
			make_disk(disk);
			machine m;
			m.set_host(&host);
			check(!m.set_memory_kb(16) && !m.set_memory_kb(704) && m.set_memory_kb(256),
			      "a booted machine has 32 KB to 640 KB of memory");
			m.attach_disk(0x80, &disk, {20, 16, 63}, true);
			m.power_on(0x80);
			machine_state& s = m.state();
			// mov ax,4000h / mov ds,ax / mov byte [0],55h / mov bl,[0] / int 12h / hlt
			const uint8_t probe[] = {0xb8, 0x00, 0x40, 0x8e, 0xd8, 0xc6, 0x06, 0x00, 0x00,
			                         0x55, 0x8a, 0x1e, 0x00, 0x00, 0xcd, 0x12, 0xf4};
			load_code(m, probe, sizeof(probe));
			s.pic.master.irr = 0;
			step(m, 10);
			check(s.cpu.ax() == 256 && read16(s, bda_segment, 0x13) == 256 && s.cpu.bl() == 0xff,
			      "with 256 KB fitted INT 12h says so and nothing answers above it");
		}
		{
			ram_host host;
			ram_drive floppy(2880);
			make_disk(floppy);
			floppy.bytes[510] = floppy.bytes[511] = 0;
			machine m;
			m.set_host(&host);
			m.attach_disk(0x00, &floppy, {80, 2, 18}, true);
			check(m.power_on(0x00), "a floppy boots without the 55AAh signature");
			run(m, host, 4);
			check(host.video == std::string("BCU\0", 4), "a floppy has CHS only");

			// mov ah,08h / mov dl,00h / int 13h / hlt
			const uint8_t parameters[] = {0xb4, 0x08, 0xb2, 0x00, 0xcd, 0x13, 0xf4};
			load_code(m, parameters, sizeof(parameters));
			m.state().pic.master.irr = 0;
			step(m, 8);
			const cpu_state& c = m.state().cpu;
			check(c.bl() == 4 && c.cx() == 0x4f12 && c.dx() == 0x0101 && c.es() == 0xf000 && c.di() == 0xefc7,
			      "AH=08h reports a 1.44 MB drive and its parameter table");
		}
		{
			machine m;
			check(!m.power_on(0x80) && strstr(m.error(), "nothing to boot") != nullptr,
			      "with no disk there is nothing to boot");
		}

		// ddc's INT 13h builtin, as DISKINFO uses it. Mapped, there is no disk:
		// a reset works and anything else is a bad command, with the carry set.
		const char* disk_program = "int __int13(int ax, int bx, int cx, int dx);\n"
								   "int __int21(int ax, int bx, int cx, int dx);\n"
								   "extern int __cf;\n"
								   "int main(void) {\n"
								   "  int ax;\n"
								   "  __int13(0x0000, 0, 0, 0x80);\n"
								   "  __int21(0x0200, 0, 0, __cf == 0 ? 'R' : '!');\n"
								   "  ax = __int13(0x0800, 0, 0, 0x80);\n"
								   "  __int21(0x0200, 0, 0, __cf != 0 && (ax >> 8) == 1 ? 'F' : '!');\n"
								   "  return 0;\n"
								   "}\n";
		std::vector<uint8_t> image;
		check(compile_text(disk_program, image, "disk.c"), "a program calling __int13 compiles");
		if (!image.empty())
			check(run_image(image, nullptr).contains("RF"), "__int13 reaches INT 13h and reports the carry");

		// A BIOS whose AH=08h changes DI, as one hands back a floppy's
		// parameter table in ES:DI: the variables kept in SI and DI survive it.
		const char* di_program = "int __int13(int ax, int bx, int cx, int dx);\n"
								 "int __int21(int ax, int bx, int cx, int dx);\n"
								 "unsigned char clobber[4] = {0xbf, 0xef, 0xbe, 0xcf};\n" // mov di,0BEEFh / iret
								 "int main(void) {\n"
								 "  int i;\n"
								 "  int a;\n"
								 "  int b;\n"
								 "  __int21(0x2513, 0, 0, (int)clobber);\n"
								 "  a = 0;\n"
								 "  b = 0;\n"
								 "  for (i = 0; i < 5; i = i + 1) {\n"
								 "    __int13(0x0800, 0, 0, 0x80);\n"
								 "    a = a + i;\n"
								 "    b = b + 2;\n"
								 "  }\n"
								 "  __int21(0x0200, 0, 0, a == 10 && b == 10 && i == 5 ? 'D' : '!');\n"
								 "  return 0;\n"
								 "}\n";
		check(compile_text(di_program, image, "di.c"),
		      "a program keeping variables in registers across __int13 compiles");
		if (!image.empty()) check(run_image(image, nullptr).contains('D'), "__int13 puts DI back");
	}

	// Compiles examples/xtree/ with ddc into a small-model MZ .EXE and drives
	// its interactive commands on the strict 8086 processor model against a
	// real scratch directory tree.
	void test_xtree()
	{
		namespace fs = std::filesystem;
		fs::path xtree_dir;
		for (const char* candidate : {"examples/xtree", "../examples/xtree", "../../examples/xtree"})
		{
			std::error_code ec;
			if (fs::is_regular_file(fs::path(candidate) / "xtree.c", ec))
			{
				xtree_dir = candidate;
				break;
			}
		}
		check(!xtree_dir.empty(), "xtree sources are present");
		if (xtree_dir.empty()) return;

		struct file_sources
		{
			DdcSources base;
			std::vector<uint8_t> bytes;
		};
		const auto load_file = [](DdcSources* self, const char* path, const void** bytes, size_t* size) -> int
		{
			auto* fs_src = reinterpret_cast<file_sources*>(self);
			std::ifstream in(path, std::ios::binary);
			if (!in) return 0;
			fs_src->bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			*bytes = fs_src->bytes.data();
			*size = fs_src->bytes.size();
			return 1;
		};

		const std::string unit_paths[5] = {
			(xtree_dir / "xtree.c").string(),  (xtree_dir / "dosio.c").string(), (xtree_dir / "tree.c").string(),
			(xtree_dir / "screen.c").string(), (xtree_dir / "ops.c").string(),
		};
		const char* units[5] = {
			unit_paths[0].c_str(), unit_paths[1].c_str(), unit_paths[2].c_str(),
			unit_paths[3].c_str(), unit_paths[4].c_str(),
		};

		// Confirm XTree exceeds one 64 KiB .COM segment and needs small-model .EXE.
		{
			file_sources src{{load_file}, {}};
			DdcDosOptions com_opts;
			ddc_dos_options_init(&com_opts);
			com_opts.cpu = DDC_CPU_8086;
			com_opts.format = DDC_DOS_COM;
			DdcDosResult com_res;
			const bool ok = ddc_dos_compile(units, 5, &src.base, &com_opts, &com_res) != 0;
			check(!ok && com_res.diagnostics_json != nullptr &&
			          std::string(com_res.diagnostics_json).contains("ddc.dos.image-too-large"),
			      "xtree exceeds one 64 KiB .COM segment");
			ddc_dos_result_free(&com_res);
		}

		std::vector<uint8_t> image;
		{
			file_sources src{{load_file}, {}};
			DdcDosOptions opts;
			ddc_dos_options_init(&opts);
			opts.cpu = DDC_CPU_8086;
			opts.format = DDC_DOS_EXE;
			opts.stack_size = 3072;
			DdcDosResult res;
			const bool ok = ddc_dos_compile(units, 5, &src.base, &opts, &res) != 0;
			if (!ok && res.diagnostics != nullptr) printf("%s", res.diagnostics);
			check(ok && res.image_size >= 32 && res.image[0] == 'M' && res.image[1] == 'Z',
			      "xtree compiles to a small-model MZ .EXE for 8086");
			if (ok) image.assign(res.image, res.image + res.image_size);
			ddc_dos_result_free(&res);
		}
		if (image.empty()) return;

		const scratch_folder scratch;
		if (scratch.path().empty()) return;
		const fs::path& root = scratch.path();
		std::error_code ec;
		fs::create_directories(root / "ALPHA", ec);
		fs::create_directories(root / "BETA" / "SUB", ec);
		const auto write_text = [](const fs::path& p, const char* text)
		{
			std::ofstream out(p, std::ios::binary);
			out.write(text, std::streamsize(strlen(text)));
		};
		write_text(root / "README.TXT", "Hello 5150 XTree!\r\nSecond line.\r\n");
		write_text(root / "ALPHA" / "NOTES.TXT", "Alpha notes\r\n");
		write_text(root / "ALPHA" / "DATA.BIN", "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF");
		write_text(root / "BETA" / "SUB" / "DEEP.TXT", "Deep file\r\n");

		folder_host host;
		check(host.set_root(root.string().c_str()), "xtree scratch drive mounted");

		machine m;
		m.set_cpu_model(cpu_model::i8086_strict);
		m.set_host(&host);
		check(m.load_program(image.data(), uint32_t(image.size()), "C:\\XTREE.EXE", ""), "xtree loads as MZ .EXE");

		const auto step_frames = [&](int n)
		{
			for (int i = 0; i < n && !m.exited(); ++i) m.exec(m.cycles_per_frame());
		};
		const auto send_key = [&](uint8_t scan, uint8_t ascii)
		{
			bios_push_key(m.state(), scan, ascii);
			step_frames(4);
		};
		const auto send_text = [&](const char* text)
		{
			for (const char* p = text; *p != 0; ++p)
			{
				bios_push_key(m.state(), 0, uint8_t(*p));
				step_frames(2);
			}
		};
		const auto screen_text = [&]()
		{
			char buf[8192] = {};
			m.text_screen(buf, sizeof(buf));
			return std::string(buf);
		};

		step_frames(15);
		std::string scr = screen_text();
		check(scr.contains("Path: C:\\") && scr.contains("ALPHA") && scr.contains("BETA") && scr.contains("SUB") &&
		          scr.contains("README") && scr.contains("DISK Statistics"),
		      "xtree scans and displays directory tree and stats on strict 8086");

		// Branch view on BETA shows BETA\SUB\DEEP.TXT
		send_key(0x50, 0); // Down -> ALPHA
		send_key(0x50, 0); // Down -> BETA
		send_key(0x30, 'b');
		scr = screen_text();
		check(scr.contains("[BRANCH:Name]") && scr.contains("DEEP") && scr.contains("Path: C:\\BETA\\SUB"),
		      "xtree branch view lists subdirectory files");
		send_key(0x01, 27); // Esc -> Dir Window

		// Showall, Alt-menu via Tab, Display cycle, Sort by Size
		send_key(0x1f, 's');
		scr = screen_text();
		check(scr.contains("[SHOWALL:Name]") && scr.contains("DATA") && scr.contains("DEEP") && scr.contains("NOTES") &&
		          scr.contains("README"),
		      "xtree showall lists all disk files");
		send_key(0x0f, 9); // Tab -> ALT FILE menu
		check(screen_text().contains("ALT FILE"), "xtree TAB toggles ALT command menu");
		send_key(0x21, 'f'); // Alt+F -> 2-col
		send_key(0x0f, 9);
		send_key(0x21, 'f'); // Alt+F -> 1-col (date/time/attrs)
		send_key(0x0f, 9);
		send_key(0x1f, 's'); // Alt+S -> Sort prompt
		send_key(0x1f, 's'); // Sort by Size
		check(screen_text().contains("[SHOWALL:Size]"), "xtree sorts files by size");
		send_key(0x0f, 9);
		send_key(0x1f, 's');
		send_key(0x31, 'n'); // back to Name

		// Filespec filter *.TXT and restore *.*
		send_key(0x21, 'f');
		send_text("*.TXT");
		send_key(0x1c, 13);
		scr = screen_text();
		check(scr.contains("FILE: *.TXT") && !scr.contains("DATA"), "xtree filespec filters matching files");
		send_key(0x21, 'f');
		send_text("*.*");
		send_key(0x1c, 13);
		check(screen_text().contains("FILE: *.*") && screen_text().contains("DATA"),
		      "xtree filespec restores all files");

		// Tag DATA.BIN with Space, open Ctrl+S Tagged Showall, then Ctrl+U untag all
		send_key(0x39, ' ');
		send_key(0x01, 27); // Esc -> Dir
		send_key(0x1f, 19); // Ctrl+S -> Tagged Showall
		scr = screen_text();
		check(scr.contains("[TAGGED:Name]") && scr.contains("DATA") && !scr.contains("README"),
		      "xtree Ctrl+S shows only tagged files");
		send_key(0x16, 21); // Ctrl+U -> untag all (returns to Dir)

		// View README.TXT in Text mode, Hex mode, and Search
		send_key(0x47, 0);  // Home -> root
		send_key(0x1c, 13); // Enter -> File Window
		send_key(0x2f, 'v');
		scr = screen_text();
		check(scr.contains("VIEW: C:\\README.TXT") && scr.contains("[TXT]") && scr.contains("Hello 5150 XTree!"),
		      "xtree text viewer shows file contents");
		send_key(0x23, 'h');
		scr = screen_text();
		check(scr.contains("[HEX]") && scr.contains("00000000:") && scr.contains("48 65 6C 6C 6F"),
		      "xtree hex viewer dumps bytes and ASCII");
		send_key(0x23, 'h');
		send_key(0x35, '/');
		send_text("Second");
		send_key(0x1c, 13);
		check(screen_text().contains("Second line."), "xtree viewer text search finds match");
		send_key(0x01, 27); // Esc -> File Window

		// Copy README.TXT -> \ALPHA\COPY.TXT
		send_key(0x2e, 'c');
		send_text("COPY.TXT");
		send_key(0x1c, 13);
		send_text("\\ALPHA");
		send_key(0x1c, 13);
		check(fs::is_regular_file(root / "ALPHA" / "COPY.TXT", ec), "xtree copies a file to another directory");

		// Rename ALPHA\COPY.TXT -> RENAMED.TXT, toggle Read-Only attr, Move to \BETA, Delete
		send_key(0x01, 27); // Esc -> Dir
		send_key(0x47, 0);  // Home -> root
		send_key(0x50, 0);  // Down -> ALPHA
		send_key(0x1c, 13); // Enter -> ALPHA files (COPY.TXT is first alphabetically)
		send_key(0x13, 'r');
		send_text("RENAMED.TXT");
		send_key(0x1c, 13);
		check(fs::is_regular_file(root / "ALPHA" / "RENAMED.TXT", ec) && !fs::exists(root / "ALPHA" / "COPY.TXT", ec),
		      "xtree renames a file via INT 21h AH=56h");

		send_key(0x4f, 0); // End -> RENAMED.TXT
		send_key(0x1e, 'a');
		send_text("+R");
		send_key(0x1c, 13);
		host_file_info info{};
		check(host.file_info("C:\\ALPHA\\RENAMED.TXT", info) && (info.attributes & 0x01) != 0,
		      "xtree sets Read-Only attribute");
		send_key(0x1e, 'a');
		send_text("-R");
		send_key(0x1c, 13);
		check(host.file_info("C:\\ALPHA\\RENAMED.TXT", info) && (info.attributes & 0x01) == 0,
		      "xtree clears Read-Only attribute");

		send_key(0x32, 'm');
		send_key(0x1c, 13); // keep name
		send_text("\\BETA");
		send_key(0x1c, 13);
		check(fs::is_regular_file(root / "BETA" / "RENAMED.TXT", ec) && !fs::exists(root / "ALPHA" / "RENAMED.TXT", ec),
		      "xtree moves a file across directories");

		send_key(0x01, 27); // Esc -> Dir
		send_key(0x47, 0);  // Home -> root
		send_key(0x50, 0);  // ALPHA
		send_key(0x50, 0);  // BETA
		send_key(0x1c, 13); // BETA files -> RENAMED.TXT
		send_key(0x20, 'd');
		send_key(0x15, 'y');
		check(!fs::exists(root / "BETA" / "RENAMED.TXT", ec), "xtree deletes a file");

		// Makedir, Rename dir, Delete dir
		send_key(0x47, 0); // Home -> root (deleting last file in BETA returned to Dir Window)
		send_key(0x32, 'm');
		send_text("NEWDIR");
		send_key(0x1c, 13);
		check(fs::is_directory(root / "NEWDIR", ec), "xtree creates a directory");
		send_key(0x13, 'r');
		send_text("RENDIR");
		send_key(0x1c, 13);
		check(fs::is_directory(root / "RENDIR", ec) && !fs::exists(root / "NEWDIR", ec), "xtree renames a directory");
		send_key(0x20, 'd');
		send_key(0x15, 'y');
		check(!fs::exists(root / "RENDIR", ec), "xtree removes an empty directory");

		// Batch tagged Alt+C (preserve tree structure into \BACKUP), Ctrl+R (*.BAK), Ctrl+D
		send_key(0x47, 0);   // Home -> root
		send_key(0x1f, 's'); // Showall
		send_key(0x21, 'f');
		send_text("*.TXT");
		send_key(0x1c, 13);
		send_key(0x14, 20);  // Ctrl+T tag all matching (*.TXT: DEEP, NOTES, README)
		send_key(0x0f, 9);   // Tab -> ALT FILE
		send_key(0x2e, 'c'); // Alt+C copy preserving directory tree
		send_text("\\BACKUP");
		send_key(0x1c, 13);
		send_key(0x15, 'y'); // auto-replace = Y
		step_frames(15);
		check(fs::is_regular_file(root / "BACKUP" / "README.TXT", ec) &&
		          fs::is_regular_file(root / "BACKUP" / "ALPHA" / "NOTES.TXT", ec) &&
		          fs::is_regular_file(root / "BACKUP" / "BETA" / "SUB" / "DEEP.TXT", ec),
		      "xtree Alt+C copies tagged files preserving directory tree");

		// Reset filespec and untag, then Ctrl+R wildcard rename and Ctrl+D batch delete in \BACKUP
		send_key(0x16, 21); // Ctrl+U untag all
		send_key(0x21, 'f');
		send_text("*.*");
		send_key(0x1c, 13);
		send_key(0x01, 27); // Esc -> Dir
		// Move to BACKUP (dirs: \, ALPHA, BACKUP, ...)
		send_key(0x47, 0);
		send_key(0x50, 0);
		send_key(0x50, 0);
		send_key(0x30, 'b'); // Branch on BACKUP -> README.TXT, NOTES.TXT, DEEP.TXT
		send_key(0x14, 20);  // Ctrl+T tag all 3 in BACKUP branch
		send_key(0x13, 18);  // Ctrl+R wildcard rename -> *.BAK
		send_text("*.BAK");
		send_key(0x1c, 13);
		check(fs::is_regular_file(root / "BACKUP" / "README.BAK", ec) &&
		          fs::is_regular_file(root / "BACKUP" / "ALPHA" / "NOTES.BAK", ec) &&
		          fs::is_regular_file(root / "BACKUP" / "BETA" / "SUB" / "DEEP.BAK", ec),
		      "xtree Ctrl+R wildcard-renames tagged files");

		send_key(0x20, 4);   // Ctrl+D delete all 3 tagged .BAK files
		send_key(0x31, 'n'); // Confirm each? N (delete all)
		step_frames(10);
		check(!fs::exists(root / "BACKUP" / "README.BAK", ec) &&
		          !fs::exists(root / "BACKUP" / "ALPHA" / "NOTES.BAK", ec) &&
		          !fs::exists(root / "BACKUP" / "BETA" / "SUB" / "DEEP.BAK", ec),
		      "xtree Ctrl+D batch-deletes tagged files");

		// eXecute a DOS command via COMSPEC /C and verify the file appears after returning
		send_key(0x47, 0); // Home -> root
		send_key(0x2d, 'x');
		send_text("echo ok > EXEC.TXT");
		send_key(0x1c, 13);
		step_frames(20);
		send_key(0x39, ' '); // "Press any key to return to XTree..."
		step_frames(15);
		check(fs::is_regular_file(root / "EXEC.TXT", ec) && screen_text().contains("EXEC"),
		      "xtree X executes a DOS command and refreshes the tree");

		// Help, Info, Available
		send_key(0x3c, 0); // F2 Help
		check(screen_text().contains("XTREE HELP"), "xtree F2 opens help screen");
		send_key(0x01, 27);
		send_key(0x0f, 9);
		send_key(0x17, 'i');
		check(screen_text().contains("Free RAM:") && screen_text().contains("Video:"),
		      "xtree Alt+I shows memory and video adapter info");
		send_key(0x39, ' ');
		send_key(0x1e, 'a');
		send_key(0x1c, 13);
		check(screen_text().contains("bytes available"), "xtree A reports available disk space");
		send_key(0x39, ' ');

		// Quit to selected directory ALPHA via Tab -> Q -> Y
		send_key(0x47, 0); // Home -> root
		send_key(0x50, 0); // Down -> ALPHA
		send_key(0x0f, 9);
		send_key(0x10, 'q');
		send_key(0x15, 'y');
		step_frames(20);
		check(m.exited() && m.exit_code() == 0 && m.state().error[0] == 0,
		      "xtree exits cleanly with zero faults on strict 8086");
		check(std::string(m.state().dos.cwd[2]) == "\\ALPHA", "xtree Alt+Q leaves DOS in the selected directory");

		// MDA mode 7 (B000h) + command-line subdirectory argument
		{
			machine mda;
			mda.set_cpu_model(cpu_model::i8086_strict);
			mda.set_host(&host);
			check(mda.load_program(image.data(), uint32_t(image.size()), "C:\\XTREE.EXE", "\\ALPHA"),
			      "xtree loads in MDA mode 7 with startup path argument");
			vga_set_mode(mda.state(), 7);
			for (int i = 0; i < 15 && !mda.exited(); ++i) mda.exec(mda.cycles_per_frame());
			char buf[8192] = {};
			mda.text_screen(buf, sizeof(buf));
			const std::string mda_scr(buf);
			check(mda_scr.contains("Path: C:\\ALPHA") && mda_scr.contains("NOTES"),
			      "xtree renders to MDA B000h and starts in the command-line directory");
			bios_push_key(mda.state(), 0x0f, 9);
			for (int i = 0; i < 4; ++i) mda.exec(mda.cycles_per_frame());
			bios_push_key(mda.state(), 0x17, 'i');
			for (int i = 0; i < 4; ++i) mda.exec(mda.cycles_per_frame());
			mda.text_screen(buf, sizeof(buf));
			check(std::string(buf).contains("MDA (B000h)"), "xtree detects MDA monochrome display");
			bios_push_key(mda.state(), 0x39, ' ');
			for (int i = 0; i < 4; ++i) mda.exec(mda.cycles_per_frame());
			bios_push_key(mda.state(), 0x10, 'q');
			for (int i = 0; i < 4; ++i) mda.exec(mda.cycles_per_frame());
			bios_push_key(mda.state(), 0x15, 'y');
			for (int i = 0; i < 20 && !mda.exited(); ++i) mda.exec(mda.cycles_per_frame());
			check(mda.exited() && mda.exit_code() == 0 && mda.state().error[0] == 0,
			      "xtree exits cleanly in MDA mode 7 on strict 8086");
		}
	}

	int run_tests()
	{
		test_cpu();
		test_cpu_386();
		test_interrupts();
		test_timer();
		test_video();
		test_dos_memory();
		test_loader();
		test_program_run();
		test_line_input();
		test_console_keys();
		test_sound();
		test_shell();
		test_shell_programs();
		for (const DdcCpu cpu : {DDC_CPU_8086, DDC_CPU_386})
		{
			compiling_for = cpu;
			test_compiler();
		}
		compiling_for = DDC_CPU_8086;
		test_compiler_refusals();
		test_xtree();
		test_keyboard();
		test_disassembler();
		test_dos_handles();
		test_command_line();
		test_dos_services();
		test_folder_host();
		test_cpu_models();
		test_disk_images();
		test_boot_mode();

		printf("%d checks, %d failures\n", checks, failures);
		return failures == 0 ? 0 : 1;
	}

	// What demu --cc and --ccbench are asked to do: the sources, ddc's options
	// and where the program goes.
	struct compile_request
	{
		std::vector<std::string> sources;
		std::vector<std::string> includes;
		std::vector<std::string> defines; // NAME or NAME=VALUE
		DdcCpu cpu = DDC_CPU_8086;
		DdcDosFormat format = DDC_DOS_COM;
		bool format_explicit = false;
		int optimisation = 2;
		int stack = 0; // ddc's own size unless given
		const char* output = nullptr;
		bool map = false;
	};

	bool has_exe_extension(const char* path)
	{
		if (path == nullptr) return false;
		const size_t length = strlen(path);
		if (length < 4 || path[length - 4] != '.') return false;
		return same_text(path + length - 4, ".exe");
	}

	// Reads the command's arguments after its name. Anything that is not an
	// option is another source; false, having said why, for one it does not know.
	bool parse_compile_request(int argc, char** argv, bool writes, compile_request& request)
	{
		for (int i = 2; i < argc; ++i)
		{
			const char* argument = argv[i];
			const bool has_value = i + 1 < argc;
			if (argument[0] != '-') request.sources.emplace_back(argument);
			else if (writes && strcmp(argument, "-o") == 0 && has_value) request.output = argv[++i];
			else if (strcmp(argument, "-I") == 0 && has_value) request.includes.emplace_back(argv[++i]);
			else if (strncmp(argument, "-I", 2) == 0 && argument[2] != 0) request.includes.emplace_back(argument + 2);
			else if (strcmp(argument, "-D") == 0 && has_value) request.defines.emplace_back(argv[++i]);
			else if (strncmp(argument, "-D", 2) == 0 && argument[2] != 0) request.defines.emplace_back(argument + 2);
			else if (strncmp(argument, "-O", 2) == 0 && argument[2] >= '0' && argument[2] <= '3' && argument[3] == 0)
				request.optimisation = argument[2] - '0';
			else if (strcmp(argument, "--cpu") == 0 && has_value)
			{
				const char* name = argv[++i];
				if (strcmp(name, "8086") != 0 && strcmp(name, "386") != 0)
				{
					printf("--cpu is 8086 or 386, not %s\n", name);
					return false;
				}
				request.cpu = strcmp(name, "386") == 0 ? DDC_CPU_386 : DDC_CPU_8086;
			}
			else if (strcmp(argument, "--format") == 0 && has_value)
			{
				const char* name = argv[++i];
				if (!same_text(name, "com") && !same_text(name, "exe"))
				{
					printf("--format is com or exe, not %s\n", name);
					return false;
				}
				request.format = same_text(name, "exe") ? DDC_DOS_EXE : DDC_DOS_COM;
				request.format_explicit = true;
			}
			else if (strcmp(argument, "--stack") == 0 && has_value)
			{
				request.stack = atoi(argv[++i]);
				if (request.stack < 256 || request.stack > 61440)
				{
					printf("--stack is from 256 to 61440 bytes\n");
					return false;
				}
			}
			else if (writes && strcmp(argument, "--map") == 0) request.map = true;
			else
			{
				printf("Unknown option %s; demu with no arguments lists them\n", argument);
				return false;
			}
		}
		if (!request.format_explicit && has_exe_extension(request.output)) request.format = DDC_DOS_EXE;
		if (!request.sources.empty()) return true;
		printf("No C source to compile\n");
		return false;
	}

	// Hands ddc each file it asks for - a source, or a place an #include may
	// be - from the host's disk: ddc opens nothing itself.
	struct disk_sources
	{
		DdcSources base;               // first, so the callback can cast its way back here
		std::vector<uint8_t> contents; // the file being handed over, alive until the next one
	};

	// A file by a name written DOS's way, with either slash, and on a system
	// whose names have case, whatever the case of each.
	std::filesystem::path find_file(const char* name)
	{
		std::string text = name;
		std::ranges::replace(text, '\\', '/');
		const std::filesystem::path path(text);
		std::error_code error;
		if (std::filesystem::exists(path, error)) return path;
#ifndef _WIN32
		std::filesystem::path at = path.root_path();
		for (const std::filesystem::path& part : path.relative_path())
		{
			std::filesystem::path match = at / part;
			if (!std::filesystem::exists(match, error))
			{
				for (const auto& entry :
				     std::filesystem::directory_iterator(at.empty() ? std::filesystem::path(".") : at, error))
				{
					if (!same_text(entry.path().filename().string().c_str(), part.string().c_str())) continue;
					match = entry.path();
					break;
				}
			}
			at = match;
		}
		return at;
#else
		return path;
#endif
	}

	int load_from_disk(DdcSources* self, const char* name, const void** bytes, size_t* size)
	{
		disk_sources* sources = reinterpret_cast<disk_sources*>(self);
		const std::filesystem::path path = find_file(name);
		std::error_code error;
		if (!std::filesystem::is_regular_file(path, error)) return 0;
		std::ifstream file(path, std::ios::binary);
		if (!file) return 0;
		sources->contents.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		*bytes = sources->contents.data();
		*size = sources->contents.size();
		return 1;
	}

	// Compiles the request's sources into a .COM with ddc, printing what it
	// has to say and, asked for one, a map of the functions kept.
	bool compile_files(const compile_request& request, std::vector<uint8_t>& image)
	{
		const auto pointers = [](const std::vector<std::string>& texts)
		{
			std::vector<const char*> list;
			list.reserve(texts.size());
			for (const std::string& text : texts) list.push_back(text.c_str());
			return list;
		};
		const std::vector<const char*> units = pointers(request.sources);
		const std::vector<const char*> includes = pointers(request.includes);
		const std::vector<const char*> defines = pointers(request.defines);

		DdcDosOptions options;
		ddc_dos_options_init(&options);
		options.include_dirs = includes.data();
		options.include_dir_count = int(includes.size());
		options.defines = defines.data();
		options.define_count = int(defines.size());
		options.cpu = request.cpu;
		options.format = request.format;
		options.optimisation = request.optimisation;
		if (request.stack != 0) options.stack_size = request.stack;

		disk_sources sources;
		sources.base.load = load_from_disk;
		DdcDosResult result;
		const bool ok = ddc_dos_compile(units.data(), int(units.size()), &sources.base, &options, &result) != 0;
		fflush(stdout);
		if (result.diagnostics != nullptr) fputs(result.diagnostics, stderr);
		if (ok && request.map)
		{
			std::vector<DdcFunction> functions(result.functions, result.functions + result.function_count);
			std::ranges::stable_sort(functions,
			                         [](const DdcFunction& a, const DdcFunction& b) { return a.size > b.size; });
			int total = 0;
			for (const DdcFunction& function : functions) total += function.size;
			printf("%d functions, %d bytes of them\n", int(functions.size()), total);
			for (const DdcFunction& function : functions)
				printf("  %6d  %04Xh  %s\n", function.size, unsigned(function.address), function.name);
		}
		if (ok)
		{
			printf("%s: %zu bytes (%d code, %d data), %d zeroed above\n",
			       std::filesystem::path(request.sources[0]).filename().string().c_str(), result.image_size,
			       result.code_size, result.data_size, result.bss_size);
			image.assign(result.image, result.image + result.image_size);
		}
		ddc_dos_result_free(&result);
		return ok;
	}

	int compile_command(const compile_request& request)
	{
		std::vector<uint8_t> image;
		if (!compile_files(request, image)) return 1;

		char target[path_size] = {};
		if (request.output != nullptr) snprintf(target, sizeof(target), "%s", request.output);
		else
		{
			const char* extension = request.format == DDC_DOS_EXE ? ".EXE" : ".COM";
			snprintf(target, sizeof(target), "%s", request.sources[0].c_str());
			char* leaf = target;
			for (char* p = target; *p != 0; ++p)
				if (*p == '\\' || *p == '/') leaf = p + 1;
			char* dot = strrchr(leaf, '.');
			if (dot != nullptr && dot != leaf) snprintf(dot, sizeof(target) - size_t(dot - target), "%s", extension);
			else
			{
				const size_t len = strlen(target);
				snprintf(target + len, sizeof(target) - len, "%s", extension);
			}
		}

		FILE* file = open_file(target, "wb");
		if (file == nullptr)
		{
			printf("Cannot write %s\n", target);
			return 1;
		}
		const bool written = fwrite(image.data(), 1, image.size(), file) == image.size();
		if (fclose(file) != 0 || !written)
		{
			printf("Cannot write %s\n", target);
			return 1;
		}
		printf("Wrote %s\n", target);
		return 0;
	}

}

int show_info(const char* path)
{
	uint8_t* data = nullptr;
	uint32_t size = 0;
	if (!read_file(path, data, size))
	{
		printf("Cannot read %s\n", path);
		return 1;
	}

	printf("%s, %u bytes\n", path, size);
	// The loader takes any file that starts with MZ for an executable, so
	// one too short to have a header is described as a broken one, not as
	// a COM file it will never be run as.
	if (size >= 2 && size < 0x20 && data[0] == 'M' && data[1] == 'Z')
	{
		printf("  format             MZ executable with a truncated header; it will not load\n");
	}
	else if (size >= 0x20 && data[0] == 'M' && data[1] == 'Z')
	{
		const auto word = [&](uint32_t offset)
		{
			return uint16_t(data[offset] | (data[offset + 1] << 8));
		};
		uint32_t image_length = uint32_t(word(0x04)) * 512;
		if (word(0x02) != 0 && image_length >= 512) image_length = image_length - 512 + word(0x02);
		const uint32_t header_length = uint32_t(word(0x08)) * 16;
		const uint32_t body_length = image_length >= header_length ? image_length - header_length : 0;
		printf("  format             MZ executable\n");
		printf("  image size         %u bytes (%u header, %u body)\n", image_length, header_length, body_length);
		printf("  relocations        %u at %04Xh\n", word(0x06), word(0x18));
		printf("  extra paragraphs   min %u, max %u\n", word(0x0a), word(0x0c));
		printf("  entry point        CS:IP %04X:%04X\n", word(0x16), word(0x14));
		printf("  initial stack      SS:SP %04X:%04X\n", word(0x0e), word(0x10));
		printf("  memory needed      %u KiB\n", (body_length + unsigned(word(0x0a)) * 16 + 1023) / 1024);
		if (word(0x18) >= 0x40 && size >= 0x40)
		{
			const uint32_t extended = uint32_t(data[0x3c] | (data[0x3d] << 8) | (data[0x3e] << 16) |
			                                   (data[0x3f] << 24));
			if (extended <= size && size - extended >= 2 && data[extended] == 'N' && data[extended + 1] == 'E')
				printf("  note               contains a Windows NE image\n");
		}
	}
	else
	{
		printf("  format             COM (loaded at PSP:0100)\n");
	}
	delete[] data;
	return 0;
}

namespace
{
	int disassemble_file(const char* path, int count)
	{
		uint8_t* data = nullptr;
		uint32_t size = 0;
		if (!read_file(path, data, size))
		{
			printf("Cannot read %s\n", path);
			return 1;
		}

		machine m;
		char directory[path_size] = {};
		char name[path_size] = {};
		split_path(path, directory, path_size, name, path_size);
		char dos_path[160] = {};
		snprintf(dos_path, sizeof(dos_path), "C:\\%.150s", name);
		if (!m.load_program(data, size, dos_path, ""))
		{
			printf("%s\n", m.error());
			delete[] data;
			return 1;
		}

		machine_state& s = m.state();
		uint16_t offset = s.cpu.ip;
		for (int i = 0; i < count; ++i)
		{
			const disassembly line = disassemble(s, s.cpu.cs(), offset);
			printf("%04X:%04X  %-14s %s\n", s.cpu.cs(), offset, line.bytes, line.text);
			offset = uint16_t(offset + line.length);
		}
		delete[] data;
		return 0;
	}

	// Mounts the folder a program lives in and loads it, which is what every
	// command that actually runs one needs.
	bool mount_and_load(const char* path, folder_host& host, machine& m, const char* command_line, char* dos_path,
	                    int dos_path_size)
	{
		uint8_t* data = nullptr;
		uint32_t size = 0;
		if (!read_file(path, data, size))
		{
			printf("Cannot read %s\n", path);
			return false;
		}

		char directory[path_size] = {};
		char name[path_size] = {};
		split_path(path, directory, path_size, name, path_size);
		if (!host.set_root(directory))
		{
			printf("Cannot mount %s\n", directory);
			delete[] data;
			return false;
		}

		m.set_host(&host);
		snprintf(dos_path, size_t(dos_path_size), "C:\\%s", name);
		const bool loaded = m.load_program(data, size, dos_path, command_line);
		if (!loaded) printf("%s\n", m.error());
		delete[] data;
		return loaded;
	}

	// What ddc's output costs the guest: the size of the image, and the work
	// the program does to run to completion, which the host-side --bench
	// numbers cannot show. The program runs from memory with an empty folder
	// of its own as its drive, removed afterwards, so nothing is left behind.
	int compile_bench_command(const compile_request& request)
	{
		std::vector<uint8_t> image;
		if (!compile_files(request, image)) return 1;

		const scratch_folder drive;
		folder_host host;
		if (drive.path().empty() || !host.set_root(drive.path().string().c_str()))
		{
			printf("Cannot make a folder for the program's drive\n");
			return 1;
		}
		machine m;
		m.set_host(&host);
		if (!m.load_program(image.data(), uint32_t(image.size()),
		                    request.format == DDC_DOS_EXE ? "C:\\CCBENCH.EXE" : "C:\\CCBENCH.COM", ""))
		{
			printf("%s\n", m.error());
			return 1;
		}
		m.set_render_enabled(false);

		machine_state& s = m.state();
		const moment started = now();
		for (int frame = 0; frame < 36000 && !m.exited(); ++frame) m.exec(m.cycles_per_frame());
		const double elapsed = milliseconds_since(started);
		if (!m.exited())
		{
			printf("The benchmark did not finish\n");
			return 1;
		}
		printf("exit code %u, %llu instructions, %llu cycles\n", s.exit_code,
		       static_cast<unsigned long long>(s.cpu.instructions), static_cast<unsigned long long>(s.cycles));
		printf("emulated in %.3f ms\n", elapsed);
		if (s.error[0] != 0) printf("first problem: %s\n", s.error);
		return 0;
	}

	int run_program(const char* path, int frames, bool show_screen, bool trace, bool show_state,
	                const char* command_line, int trace_tail, const char* bmp_path, const char* wav_path,
	                const char* keys, int key_delay)
	{
		std::error_code error;
		const bool is_directory = std::filesystem::is_directory(path, error);

		folder_host host;
		host.set_verbose(trace);
		machine m;

		if (is_directory)
		{
			if (!host.set_root(path))
			{
				printf("Cannot mount %s\n", path);
				return 1;
			}
			m.set_host(&host);
			m.state().trace = trace;

			// A folder mounts the drive and drops you at the shell prompt;
			// --args is typed in for you.
			printf("Mounted %s, at the shell prompt\n", host.root());
			m.start_shell();
			for (const char* p = command_line; *p != 0;)
			{
				for (int i = 0; i < 8 && *p != 0; ++i) bios_push_key(m.state(), 0, uint8_t(*p++));
				m.exec(m.cycles_per_frame());
			}
			if (command_line[0] != 0) bios_push_key(m.state(), 0x1c, 13);
		}
		else
		{
			char dos_path[160] = {};
			if (!mount_and_load(path, host, m, command_line, dos_path, sizeof(dos_path))) return 1;
			m.state().trace = trace;
			printf("Running %s from %s for %d frames\n", dos_path, host.root(), frames);
		}

		if (trace_tail > 0)
		{
			// Instruction-level run, keeping the most recent instructions so a
			// program that fails can be read backwards from where it stopped.
			struct trace_entry
			{
				uint16_t cs, ip, ax, bx, cx, dx, si, di;
				char text[64];
			};
			const int capacity = trace_tail;
			trace_entry* ring = new trace_entry[size_t(capacity)];
			int64_t count = 0;
			machine_state& s = m.state();
			const uint64_t budget = uint64_t(frames) * m.cycles_per_frame();
			uint64_t spent = 0;
			while (spent < budget && !m.exited())
			{
				trace_entry& entry = ring[count % capacity];
				entry.cs = s.cpu.cs();
				entry.ip = s.cpu.ip;
				entry.ax = s.cpu.ax();
				entry.bx = s.cpu.bx();
				entry.cx = s.cpu.cx();
				entry.dx = s.cpu.dx();
				entry.si = s.cpu.si();
				entry.di = s.cpu.di();
				const disassembly line = disassemble(s, entry.cs, entry.ip);
				memcpy(entry.text, line.text, sizeof(entry.text));
				++count;

				const int cost = cpu_step(s);
				s.cycles += uint64_t(cost);
				spent += uint64_t(cost);
				s.pit.pending += uint64_t(cost);
				if (s.pit.pending >= s.pit.due) pit_sync(s);
			}
			const int64_t first = count > capacity ? count - capacity : 0;
			printf("--- last %lld instructions of %lld ---\n", static_cast<long long>(count - first),
			       static_cast<long long>(count));
			for (int64_t i = first; i < count; ++i)
			{
				const trace_entry& entry = ring[i % capacity];
				printf("%04X:%04X  %-26s AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X\n", entry.cs, entry.ip,
				       entry.text, entry.ax, entry.bx, entry.cx, entry.dx, entry.si, entry.di);
			}
			delete[] ring;
		}
		else
		{
			constexpr int samples_per_frame = sound_sample_rate / 60;
			std::vector<int16_t> audio;
			if (wav_path != nullptr) m.set_audio_enabled(true);
			int typed = 0;
			machine_key held = machine_key::none;
			for (int frame = 0; frame < frames && !m.exited(); ++frame)
			{
				if (held != machine_key::none)
				{
					m.key_up(held);
					held = machine_key::none;
				}
				else if (keys != nullptr && keys[typed] != 0 && frame % key_delay == 0)
				{
					held = key_from_char(keys[typed++]);
					if (held != machine_key::none) m.key_down(held);
				}
				m.exec(m.cycles_per_frame());
				if (wav_path == nullptr) continue;
				audio.resize(audio.size() + samples_per_frame);
				m.generate_audio(audio.data() + audio.size() - samples_per_frame, samples_per_frame);
			}
			if (wav_path != nullptr)
			{
				int peak = 0;
				for (const int16_t sample : audio)
				{
					const int level = sample < 0 ? -int(sample) : int(sample);
					if (level > peak) peak = level;
				}
				if (write_wav(wav_path, audio.data(), uint32_t(audio.size())))
					printf("Wrote %s (%.1f s, peak %d of 32767)\n", wav_path, double(audio.size()) / sound_sample_rate,
					       peak);
				else printf("Cannot write %s\n", wav_path);
			}
		}

		machine_state& s = m.state();
		if (m.exited()) printf("Program exited with code %u\n", s.exit_code);
		else printf("Still running after %d frames\n", frames);
		if (s.error[0] != 0) printf("First problem: %s\n", s.error);

		if (show_state)
		{
			debug_state state{};
			debug_capture(s, state);
			char text[2048] = {};
			debug_format(state, text, sizeof(text));
			printf("%s", text);
		}

		if (show_screen)
		{
			char screen[8192] = {};
			m.text_screen(screen, sizeof(screen));
			printf("--- video mode %02Xh, %dx%d ---\n%s", s.vga.mode, s.vga.width, s.vga.height, screen);
		}

		if (bmp_path != nullptr)
		{
			vga_render(s);
			if (write_bmp(bmp_path, m.framebuffer(), m.width(), m.height()))
				printf("Wrote %s (%dx%d)\n", bmp_path, m.width(), m.height());
			else printf("Cannot write %s\n", bmp_path);
		}
		return 0;
	}

	// What the interpreter actually costs, and therefore what cpu_hz a 60 Hz
	// frame could afford.
	struct bench_pass
	{
		double seconds = 0;
		uint64_t instructions = 0;
		uint64_t cycles = 0;
		int frames = 0;
		bool exited = false;
	};

	bench_pass bench_measure(machine& m, double seconds, bool render)
	{
		m.set_render_enabled(render);
		machine_state& s = m.state();
		const uint64_t instructions = s.cpu.instructions;
		const uint64_t cycles = s.cycles;

		const moment start = now();

		bench_pass pass;
		do
		{
			m.exec(m.cycles_per_frame());
			++pass.frames;
			pass.seconds = milliseconds_since(start) / 1000.0;
		} while (pass.seconds < seconds && !m.exited());

		pass.instructions = s.cpu.instructions - instructions;
		pass.cycles = s.cycles - cycles;
		pass.exited = m.exited();
		return pass;
	}

	void bench_report(const char* label, const bench_pass& pass, uint32_t cpu_hz)
	{
		const double rate = pass.seconds > 0 ? double(pass.cycles) / pass.seconds : 0;
		printf("  %-12s %10.1f M %11.1f %10.1fx %14.1f\n", label,
		       pass.seconds > 0 ? double(pass.instructions) / pass.seconds / 1e6 : 0, rate / 1e6,
		       cpu_hz > 0 ? rate / double(cpu_hz) : 0,
		       pass.instructions > 0 ? double(pass.cycles) / double(pass.instructions) : 0);
	}

	int run_bench(const char* path, double seconds, int warmup, uint32_t cpu_hz, const char* command_line)
	{
		folder_host host;
		machine m;
		char dos_path[160] = {};
		if (!mount_and_load(path, host, m, command_line, dos_path, sizeof(dos_path))) return 1;
		if (cpu_hz > 0) m.state().cpu_hz = cpu_hz;

		printf("Benchmarking %s from %s\n", dos_path, host.root());
		printf("  warmup %d frames, %.1f s per pass, cpu_hz %u\n\n", warmup, seconds, m.state().cpu_hz);
		for (int frame = 0; frame < warmup && !m.exited(); ++frame) m.exec(m.cycles_per_frame());
		if (m.exited())
		{
			printf("Program exited during warmup with code %u\n", m.state().exit_code);
			return 1;
		}

		printf("  pass         instructions/s   guest MHz   real-time   cycles/instr\n");
		const bench_pass full = bench_measure(m, seconds, true);
		bench_report("full", full, m.state().cpu_hz);
		bench_pass bare;
		if (!full.exited)
		{
			bare = bench_measure(m, seconds, false);
			bench_report("no render", bare, m.state().cpu_hz);
		}
		m.set_render_enabled(true);

		const double full_rate = full.seconds > 0 ? double(full.cycles) / full.seconds : 0;
		const double bare_rate = bare.seconds > 0 ? double(bare.cycles) / bare.seconds : 0;
		printf("\n");
		if (bare_rate > 0) printf("  vga_render is %.0f%% of the frame\n", (1.0 - full_rate / bare_rate) * 100.0);
		printf("  sustains 60 fps at cpu_hz = %.1f MHz (%.1fx the configured %.1f MHz)\n", full_rate / 1e6,
		       full_rate / double(m.state().cpu_hz), double(m.state().cpu_hz) / 1e6);

		machine_state& s = m.state();
		printf("  video mode %02Xh %dx%d, %d frames measured%s\n", s.vga.mode, s.vga.width, s.vga.height, full.frames,
		       full.exited ? ", program exited during the pass" : "");
		if (s.error[0] != 0) printf("  first problem: %s\n", s.error);
		return 0;
	}

	void usage()
	{
		printf("demu - DOS program runner, debugger and test suite (libdos)\n\n"
		       "  demu --test                       run the behavioural test suite\n"
		       "  demu --cc <file.c> [file.c ...] [options]\n"
		       "                                    compile C to a DOS program with ddc\n"
		       "  demu --ccbench <file.c> [file.c ...] [options]\n"
		       "                                    compile, run, and report size and work\n"
		       "  demu --info <file>                describe a DOS executable\n"
		       "  demu --disasm <file> [count]      disassemble from the entry point\n"
		       "  demu --run <file> [options]       run headlessly\n"
		       "  demu --run <folder> --args \"dir\"  mount a folder and use the shell\n"
		       "  demu --bench <file> [options]     measure interpreter throughput\n\n"
		       "Run options:\n"
		       "  --frames <n>    how many 60 Hz frames to run (default 600)\n"
		       "  --screen        print the text screen afterwards\n"
		       "  --state         print registers, memory and a disassembly window\n"
		       "  --trace         report DOS and BIOS calls as they happen\n"
		       "  --trace-tail n  print the last n instructions executed\n"
		       "  --bmp <file>    write the final frame as a bitmap\n"
		       "  --wav <file>    write the audio the program produced\n"
		       "  --keys <text>   type these keys as it runs, one every --key-delay frames\n"
		       "  --key-delay <n> frames between typed keys (default 60)\n"
		       "  --args <text>   command line to hand to the program\n\n"
		       "Bench options:\n"
		       "  --seconds <n>   wall clock per pass (default 3)\n"
		       "  --warmup <n>    frames to run before measuring (default 300)\n"
		       "  --cpu-hz <n>    emulated clock to measure at (default 8000000)\n\n"
		       "Compiler options, for --cc and --ccbench:\n"
		       "  -o <file>       where --cc writes the program (default the first source, .COM/.EXE)\n"
		       "  -I <dir>        look there for an #include\n"
		       "  -D name[=value] define a macro\n"
		       "  -O<n>           0 to 3; 2 unless given\n"
		       "  --cpu <n>       8086 or 386; still 16-bit DOS code\n"
		       "  --format <fmt>  com (default) or exe (small model MZ; also inferred from -o *.exe)\n"
		       "  --stack <bytes> the stack above the program, 256 to 61440 (default 2048)\n"
		       "  --map           with --cc, list what each function cost, largest first\n\n");
		runner_usage();
		boot_usage();
	}
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		usage();
		return 1;
	}

	const char* command = argv[1];

	// Anything but one of the -- commands is a program to run, the way the
	// original demu ran the build tools: demu [options] program [arguments].
	if (command[0] != '-' || command[1] != '-') return run_dos_program(argc - 1, argv + 1);

	if (strcmp(command, "--test") == 0) return run_tests();
	if (strcmp(command, "--cc") == 0 || strcmp(command, "--ccbench") == 0)
	{
		const bool writes = strcmp(command, "--cc") == 0;
		compile_request request;
		if (!parse_compile_request(argc, argv, writes, request)) return 1;
		return writes ? compile_command(request) : compile_bench_command(request);
	}
	if (strcmp(command, "--info") == 0 && argc > 2) return show_info(argv[2]);
	if (strcmp(command, "--disasm") == 0 && argc > 2) return disassemble_file(argv[2], argc > 3 ? atoi(argv[3]) : 32);
	if (strcmp(command, "--boot") == 0) return run_boot(argc - 2, argv + 2);
	if (strcmp(command, "--bench") == 0 && argc > 2)
	{
		double seconds = 3.0;
		int warmup = 300;
		uint32_t bench_hz = 0;
		const char* bench_args = "";
		for (int i = 3; i < argc; ++i)
		{
			if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) seconds = atof(argv[++i]);
			else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = atoi(argv[++i]);
			else if (strcmp(argv[i], "--cpu-hz") == 0 && i + 1 < argc) bench_hz = uint32_t(atoi(argv[++i]));
			else if (strcmp(argv[i], "--args") == 0 && i + 1 < argc) bench_args = argv[++i];
		}
		return run_bench(argv[2], seconds, warmup, bench_hz, bench_args);
	}

	const char* path = nullptr;
	if (strcmp(command, "--run") == 0 && argc > 2) path = argv[2];
	if (path == nullptr)
	{
		usage();
		return 1;
	}

	int frames = 600;
	bool screen = false;
	bool trace = false;
	bool state = false;
	int trace_tail = 0;
	const char* command_line = "";
	const char* bmp_path = nullptr;
	const char* wav_path = nullptr;
	const char* keys = nullptr;
	int key_delay = 60;
	for (int i = 2; i < argc; ++i)
	{
		if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atoi(argv[++i]);
		else if (strcmp(argv[i], "--screen") == 0) screen = true;
		else if (strcmp(argv[i], "--trace") == 0) trace = true;
		else if (strcmp(argv[i], "--state") == 0) state = true;
		else if (strcmp(argv[i], "--trace-tail") == 0 && i + 1 < argc) trace_tail = atoi(argv[++i]);
		else if (strcmp(argv[i], "--bmp") == 0 && i + 1 < argc) bmp_path = argv[++i];
		else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) wav_path = argv[++i];
		else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) keys = argv[++i];
		else if (strcmp(argv[i], "--key-delay") == 0 && i + 1 < argc) key_delay = atoi(argv[++i]);
		else if (strcmp(argv[i], "--args") == 0 && i + 1 < argc) command_line = argv[++i];
	}
	if (key_delay < 2) key_delay = 2;
	return run_program(path, frames, screen, trace, state, command_line, trace_tail, bmp_path, wav_path, keys,
	                   key_delay);
}
