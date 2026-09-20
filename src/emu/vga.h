#ifndef DOS_VGA_H
#define DOS_VGA_H

// libdos by Zac Walker
//
// IBM VGA/EGA/CGA display adapter: 256 KiB of display memory with the planar
// write logic, the sequencer / CRTC / graphics / attribute register files, the
// 256-entry DAC, and a renderer that turns all of that into a 32-bit frame
// buffer. No host types appear here - the host presents the pixels.

#include "dos-base.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DOS_VGA_MAX_WIDTH = DOS_PICTURE_MAX_WIDTH,
	DOS_VGA_MAX_HEIGHT = DOS_PICTURE_MAX_HEIGHT,
	DOS_VGA_PLANE_SIZE = 0x10000
};

// How CPU addresses in the A0000-BFFFF window reach display memory.
typedef enum dos_vga_mapping
{
	DOS_VGA_PLANAR,   // one address per plane, gated by the write mask and latches
	DOS_VGA_ODD_EVEN, // address bit 0 picks the plane (text and CGA modes)
	DOS_VGA_CHAIN4,   // address bits 0-1 pick the plane (mode 13h)
} dos_vga_mapping;

typedef enum dos_vga_render_mode
{
	DOS_VGA_RENDER_TEXT,
	DOS_VGA_RENDER_CGA2,    // 640x200 1bpp
	DOS_VGA_RENDER_CGA4,    // 320x200 2bpp
	DOS_VGA_RENDER_PLANAR4, // EGA/VGA 16 colour
	DOS_VGA_RENDER_LINEAR8, // 256 colour
} dos_vga_render_mode;

typedef struct dos_vga_state
{
	// Display memory held plane-interleaved: byte `offset` of plane `p` is at
	// mem[offset * 4 + p]. That makes mode 13h a plain linear array and keeps
	// the planar renderer's inner loop to one indexed read per plane.
	uint8_t mem[DOS_VGA_PLANE_SIZE * 4];

	uint8_t seq[8];
	uint8_t crtc[32];
	uint8_t gfx[16];
	uint8_t attr[32];
	uint8_t seq_index, crtc_index, gfx_index, attr_index;
	bool attr_flipflop;  // 3C0 alternates between index and data writes
	uint8_t misc_output; // power-on 67h
	uint8_t feature_control;
	uint8_t cga_mode_control; // port 3D8
	uint8_t cga_color_select; // port 3D9

	uint8_t latch[4];

	uint8_t dac[256][3]; // 6-bit components, as written through 3C9
	uint8_t dac_write_index, dac_read_index;
	uint8_t dac_channel; // 0 to 2: the component the next 3C9 access is of
	uint8_t dac_mask;    // power-on FFh

	// Character generator. Seeded from the built-in ROM font; a program that
	// uploads its own font through INT 10h AX=1100 replaces entries here.
	uint8_t font[256 * 32];

	uint8_t mode; // BIOS mode number, power-on 3
	dos_vga_mapping mapping;
	dos_vga_render_mode render_mode;
	uint32_t width, height;           // the picture, power-on 720 x 400; at most DOS_VGA_MAX_WIDTH x MAX_HEIGHT
	uint32_t text_columns, text_rows; // power-on 80 x 25
	uint32_t char_height;             // power-on 16
	uint32_t display_start;

	uint8_t page;
	uint8_t cursor_x[8], cursor_y[8];
	uint8_t cursor_start, cursor_end; // power-on 14 and 15
	bool cursor_visible;

	uint64_t frame;
	uint32_t framebuffer[DOS_VGA_MAX_WIDTH * DOS_VGA_MAX_HEIGHT];
	bool render_enabled;
	bool dirty;
} dos_vga_state;

void dos_vga_reset(dos_vga_state* v);
void dos_vga_set_mode(dos_machine* s, uint8_t mode);

uint8_t dos_vga_mem_read(dos_machine* s, uint32_t addr);
void dos_vga_mem_write(dos_machine* s, uint32_t addr, uint8_t value);

uint8_t dos_vga_port_read(dos_machine* s, uint16_t port);
void dos_vga_port_write(dos_machine* s, uint16_t port, uint8_t value);

void dos_vga_render(dos_machine* s);

// Text-mode helpers shared with the BIOS INT 10h implementation.
void dos_vga_write_char(dos_machine* s, uint8_t page, uint8_t ch, uint8_t attr, bool use_attr);
// Scrolls the window from column left, row top to column right, row bottom up by lines, filling what comes in with
// blanks of attr; 0 lines, or more than the window has, blanks all of it.
void dos_vga_scroll_up(dos_machine* s, uint32_t lines, uint8_t attr, uint32_t left, uint32_t top, uint32_t right,
                       uint32_t bottom);
// A pixel of a graphics mode, by its place on the picture; one off the picture is not drawn, and reads as 0.
void dos_vga_set_pixel(dos_machine* s, uint32_t x, uint32_t y, uint8_t colour);
uint8_t dos_vga_get_pixel(dos_machine* s, uint32_t x, uint32_t y);
uint32_t dos_vga_dac_colour(const dos_vga_state* v, uint8_t index);

extern const uint8_t dos_rom_font_8x8[256 * 8];

#ifdef __cplusplus
}
#endif

#endif
