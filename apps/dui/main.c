/* libdos by Zac Walker
 *
 * dui's entry: its allocator, its configuration and its callbacks to the platform's loop, which reads the process's own
 * command line - agent mode's switches among it - and runs until the window closes. -test is looked for here as well,
 * since a headless run is configured before the loop begins: it keeps no files. */

#include "dui.h"

/* Whether arg is -test or /test, in any case. */
static bool is_test_switch(const char* arg)
{
	static const char word[] = "test";
	size_t i;
	if (arg[0] != '-' && arg[0] != '/')
	{
		return false;
	}
	for (i = 0; i < sizeof word - 1; ++i)
	{
		const char c = arg[i + 1];
		if (c != word[i] && c != (char)(word[i] - 'a' + 'A'))
		{
			return false;
		}
	}
	return arg[sizeof word] == 0;
}

int main(int argc, char** argv)
{
	bool headless = false;
	pf_config config;
	pf_app callbacks;
	int i;
	for (i = 1; i < argc; ++i)
	{
		headless = headless || is_test_switch(argv[i]);
	}
	config = dui_config(dui_heap(), dd_view_string_make(NULL, 0), headless);
	callbacks = dui_callbacks();
	return pf_run(&config, &callbacks);
}
