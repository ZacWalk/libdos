/* libdos by Zac Walker
 *
 * The base every libdos source file uses beside dd.h: stopping on a broken invariant, the checked view, slice and text
 * accessors over dd.h's types, and text built into a caller's storage. The arena, the packer, the block resolvers, the
 * bounded reader and writer and checked arithmetic are dd.h's. Internal: no public header includes it. */

#ifndef DOS_BASE_H
#define DOS_BASE_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Stopping ----------------------------------------------------------------------------------------------- */

/* A broken invariant: a bug, never malformed input. Reports what failed and where, then stops the program. */
#ifdef __cplusplus
[[noreturn]] void dos_trap(const char* what, const char* file, int line);
#else
_Noreturn void dos_trap(const char* what, const char* file, int line);
#endif

#define DOS_CHECK(condition) ((condition) ? (void)0 : dos_trap(#condition, __FILE__, __LINE__))

/* ---- Views and slices --------------------------------------------------------------------------------------- */

/* A view of len bytes at p, which must not be null unless len is 0. */
static inline dd_view_u8 dos_view_u8_make(const uint8_t* p, size_t len)
{
	dd_view_u8 v;
	DOS_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

/* [off, off + len) of v. */
static inline dd_view_u8 dos_view_u8_sub(dd_view_u8 v, size_t off, size_t len)
{
	DOS_CHECK(off <= v.len && len <= v.len - off);
	return dos_view_u8_make(v.p != NULL ? v.p + off : NULL, len);
}

/* Everything from off to the end. */
static inline dd_view_u8 dos_view_u8_from(dd_view_u8 v, size_t off)
{
	DOS_CHECK(off <= v.len);
	return dos_view_u8_sub(v, off, v.len - off);
}

static inline uint8_t dos_view_u8_at(dd_view_u8 v, size_t i)
{
	DOS_CHECK(i < v.len);
	return v.p[i];
}

/* A slice of len bytes at p, which must not be null unless len is 0. */
static inline dd_slice_u8 dos_slice_u8_make(uint8_t* p, size_t len)
{
	dd_slice_u8 s;
	DOS_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_u8 dos_slice_u8_sub(dd_slice_u8 s, size_t off, size_t len)
{
	DOS_CHECK(off <= s.len && len <= s.len - off);
	return dos_slice_u8_make(s.p != NULL ? s.p + off : NULL, len);
}

/* Copies all of src to the start of dst, which must be large enough. They may overlap. */
static inline void dos_slice_u8_copy(dd_slice_u8 dst, dd_view_u8 src)
{
	DOS_CHECK(src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len);
	}
}

static inline void dos_slice_u8_fill(dd_slice_u8 dst, uint8_t value)
{
	if (dst.len != 0)
	{
		memset(dst.p, value, dst.len);
	}
}

/* ---- Text --------------------------------------------------------------------------------------------------- */

/* The text of len bytes at p, which must not be null unless len is 0. */
static inline dd_string dos_string_make(const uint8_t* p, size_t len)
{
	dd_string s;
	DOS_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_string dos_string_sub(dd_string s, size_t off, size_t len)
{
	DOS_CHECK(off <= s.len && len <= s.len - off);
	return dos_string_make(s.p != NULL ? s.p + off : NULL, len);
}

/* Text built into a caller's storage. What does not fit is cut, and `truncated` says so. p[len] is always 0, so the
   text can be handed on as a C string. */
typedef struct dos_string_buf
{
	uint8_t* p;
	size_t len;
	size_t cap; /* the most text it holds: the storage's size less the terminator */
	bool truncated;
} dos_string_buf;

static inline dos_string_buf dos_string_buf_make(dd_slice_u8 storage)
{
	dos_string_buf b;
	b.p = storage.len != 0 ? storage.p : NULL; /* no room even for the terminator: nothing is ever written */
	b.len = 0;
	b.cap = storage.len != 0 ? storage.len - 1 : 0;
	b.truncated = false;
	if (b.p != NULL)
	{
		b.p[0] = 0;
	}
	return b;
}

static inline void dos_string_buf_add(dos_string_buf* b, dd_string s)
{
	size_t take = s.len;
	if (take > b->cap - b->len)
	{
		take = b->cap - b->len;
		b->truncated = true;
	}
	if (take != 0)
	{
		memcpy(b->p + b->len, s.p, take);
	}
	b->len += take;
	if (b->p != NULL)
	{
		b->p[b->len] = 0;
	}
}

static inline void dos_string_buf_add_u64(dos_string_buf* b, uint64_t value)
{
	uint8_t digits[20];
	size_t n = 0;
	do
	{
		digits[sizeof digits - 1 - n] = (uint8_t)('0' + value % 10);
		value /= 10;
		++n;
	} while (value != 0);
	dos_string_buf_add(b, dos_string_make(digits + sizeof digits - n, n));
}

static inline dd_string dos_string_buf_text(const dos_string_buf* b)
{
	return dos_string_make(b->p, b->len);
}

#ifdef __cplusplus
}
#endif

#endif
