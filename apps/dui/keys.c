/* libdos by Zac Walker
 *
 * See dui.h: the window's keys as the machine's, which the machine numbers by their place in the keyboard's scancode
 * table, and the key a typed character is made by on a US keyboard. A key the machine has not got is DOS_KEY_NONE, and
 * left to the system. */

#include "dui.h"

/* A to Z, in the alphabet's order, as the machine names them. */
static const dos_machine_key dui_letters[26] = {
	DOS_KEY_A, DOS_KEY_B, DOS_KEY_C, DOS_KEY_D, DOS_KEY_E, DOS_KEY_F, DOS_KEY_G, DOS_KEY_H, DOS_KEY_I,
	DOS_KEY_J, DOS_KEY_K, DOS_KEY_L, DOS_KEY_M, DOS_KEY_N, DOS_KEY_O, DOS_KEY_P, DOS_KEY_Q, DOS_KEY_R,
	DOS_KEY_S, DOS_KEY_T, DOS_KEY_U, DOS_KEY_V, DOS_KEY_W, DOS_KEY_X, DOS_KEY_Y, DOS_KEY_Z,
};

dos_machine_key dui_key_of(uint16_t key)
{
	const int32_t code = (int32_t)(key & UI_KEY_MASK);
	if (code >= UI_KEY_F1 && code <= UI_KEY_F12)
	{
		return (dos_machine_key)((int32_t)DOS_KEY_F1 + (code - UI_KEY_F1));
	}
	/* The digit row runs 1 to 9 and then 0, which is the order of its scancodes. */
	if (code >= '0' && code <= '9')
	{
		return (dos_machine_key)((int32_t)DOS_KEY_NUM1 + (code - '0' + 9) % 10);
	}
	if (code >= 'A' && code <= 'Z')
	{
		return dui_letters[code - 'A'];
	}
	if (code >= UI_KEY_NUMPAD_0 && code <= UI_KEY_NUMPAD_0 + 9)
	{
		return (dos_machine_key)((int32_t)DOS_KEY_KEYPAD0 + (code - UI_KEY_NUMPAD_0));
	}
	switch (code)
	{
	case UI_KEY_ESCAPE: return DOS_KEY_ESCAPE;
	case UI_KEY_BACKSPACE: return DOS_KEY_BACKSPACE;
	case UI_KEY_TAB: return DOS_KEY_TAB;
	case UI_KEY_ENTER: return DOS_KEY_ENTER;
	case UI_KEY_SHIFT: return DOS_KEY_LEFT_SHIFT;
	case UI_KEY_CONTROL: return DOS_KEY_LEFT_CTRL;
	case UI_KEY_ALT: return DOS_KEY_LEFT_ALT;
	case UI_KEY_CAPS_LOCK: return DOS_KEY_CAPS_LOCK;
	case UI_KEY_SPACE: return DOS_KEY_SPACE;
	case UI_KEY_PAGE_UP: return DOS_KEY_PAGE_UP;
	case UI_KEY_PAGE_DOWN: return DOS_KEY_PAGE_DOWN;
	case UI_KEY_END: return DOS_KEY_END;
	case UI_KEY_HOME: return DOS_KEY_HOME;
	case UI_KEY_LEFT: return DOS_KEY_LEFT;
	case UI_KEY_UP: return DOS_KEY_UP;
	case UI_KEY_RIGHT: return DOS_KEY_RIGHT;
	case UI_KEY_DOWN: return DOS_KEY_DOWN;
	case UI_KEY_INSERT: return DOS_KEY_INSERT;
	case UI_KEY_DELETE: return DOS_KEY_DEL;
	case UI_KEY_NUM_LOCK: return DOS_KEY_NUM_LOCK;
	case UI_KEY_SCROLL_LOCK: return DOS_KEY_SCROLL_LOCK;
	case UI_KEY_MINUS: return DOS_KEY_MINUS;
	case UI_KEY_EQUALS: return DOS_KEY_EQUALS;
	case UI_KEY_SEMICOLON: return DOS_KEY_SEMICOLON;
	case UI_KEY_SLASH: return DOS_KEY_SLASH;
	case UI_KEY_GRAVE: return DOS_KEY_BACKTICK;
	case UI_KEY_LEFT_BRACKET: return DOS_KEY_LEFT_BRACKET;
	case UI_KEY_BACKSLASH: return DOS_KEY_BACKSLASH;
	case UI_KEY_RIGHT_BRACKET: return DOS_KEY_RIGHT_BRACKET;
	case UI_KEY_QUOTE: return DOS_KEY_QUOTE;
	case UI_KEY_COMMA: return DOS_KEY_COMMA;
	case UI_KEY_PERIOD: return DOS_KEY_PERIOD;
	case UI_KEY_MULTIPLY: return DOS_KEY_KEYPAD_STAR;
	case UI_KEY_ADD: return DOS_KEY_KEYPAD_PLUS;
	case UI_KEY_SUBTRACT: return DOS_KEY_KEYPAD_MINUS;
	case UI_KEY_DIVIDE: return DOS_KEY_KEYPAD_SLASH;
	case UI_KEY_DECIMAL: return DOS_KEY_KEYPAD_PERIOD;
	default: return DOS_KEY_NONE;
	}
}

bool dui_key_is_modifier(dos_machine_key key)
{
	return key == DOS_KEY_LEFT_SHIFT || key == DOS_KEY_RIGHT_SHIFT || key == DOS_KEY_LEFT_CTRL ||
	       key == DOS_KEY_RIGHT_CTRL || key == DOS_KEY_LEFT_ALT || key == DOS_KEY_RIGHT_ALT;
}

bool dui_character_key(uint32_t c, dos_machine_key* key, bool* shift)
{
	uint16_t typed = 0;
	bool shifted = false;
	dos_machine_key found;
	if (c == '\b')
	{
		*key = DOS_KEY_BACKSPACE;
		*shift = false;
		return true;
	}
	if (!ui_agent_key_for_character(c, &typed, &shifted))
	{
		return false;
	}
	found = dui_key_of(typed);
	if (found == DOS_KEY_NONE)
	{
		return false;
	}
	*key = found;
	*shift = shifted;
	return true;
}
