/* libdos by Zac Walker
 *
 * The base: a string buffer builds its text into storage it is given - over storage that holds nothing it is null and
 * writes nothing; over storage that holds text it cuts what does not fit and keeps the terminator. */

#include "dos-base.h"

#include "suites.h"
#include "support.h"

#include <string.h>

static void test_string_buffer(dd_test* t)
{
	uint8_t none = 0x55;
	dos_string_buf empty = dos_string_buf_make(dd_slice_u8_make(&none, 0));
	dos_string_buf_add(&empty, dos_test_str("text"));
	DD_EXPECT(t, empty.p == NULL && none == 0x55 && empty.len == 0 && empty.truncated);

	uint8_t small[4] = {0x55, 0x55, 0x55, 0x55};
	dos_string_buf cut = dos_string_buf_make(dd_slice_u8_make(small, sizeof small));
	dos_string_buf_add(&cut, dos_test_str("abcdef"));
	DD_EXPECT(t, cut.p == small && cut.len == 3 && cut.truncated && small[3] == 0);
	DD_EXPECT_STR(t, "abc", dos_string_buf_text(&cut));

	uint8_t room[32];
	dos_string_buf number = dos_string_buf_make(dd_slice_u8_make(room, sizeof room));
	dos_string_buf_add(&number, dos_test_str("n="));
	dos_string_buf_add_u64(&number, UINT64_C(18446744073709551615));
	DD_EXPECT(t, !number.truncated);
	DD_EXPECT_STR(t, "n=18446744073709551615", dos_string_buf_text(&number));
}

/* The checked accessors cut views and slices where they are told and nowhere else. */
static void test_views(dd_test* t)
{
	static const uint8_t bytes[] = {1, 2, 3, 4, 5};
	const dd_view_u8 all = dos_view_u8_make(bytes, sizeof bytes);
	const dd_view_u8 middle = dos_view_u8_sub(all, 1, 3);
	DD_EXPECT(t, middle.p == bytes + 1 && middle.len == 3);
	DD_EXPECT_EQ_U64(t, 4, dos_view_u8_at(middle, 2));
	DD_EXPECT_EQ_U64(t, 2, dos_view_u8_from(all, 3).len);
	DD_EXPECT_EQ_U64(t, 0, dos_view_u8_from(all, sizeof bytes).len);

	uint8_t target[6] = {0};
	const dd_slice_u8 slice = dos_slice_u8_make(target, sizeof target);
	dos_slice_u8_fill(slice, 9);
	dos_slice_u8_copy(dos_slice_u8_sub(slice, 1, 5), all);
	static const uint8_t expected[] = {9, 1, 2, 3, 4, 5};
	DD_EXPECT_BYTES(t, dd_view_of(expected, sizeof expected), dd_view_of(target, sizeof target));

	const dd_string text = dos_test_str("C:\\GAME.EXE");
	DD_EXPECT_STR(t, "GAME", dos_string_sub(text, 3, 4));
}

static const dd_test_case cases[] = {
	{"string_buffer", test_string_buffer},
	{"views", test_views},
};

const dd_test_suite dos_base_suite = {"base", cases, sizeof cases / sizeof cases[0]};
