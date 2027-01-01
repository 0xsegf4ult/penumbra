#include <penumbra/base.h>
#include <penumbra/window.h>
#include <penumbra/fmt.h>

#include <stdio.h>

namespace penumbra
{

[[noreturn]] void panic(const char* fmt, ...)
{
	char buf[512];

	va_list args;
	va_start(args, fmt);
	stbsp_vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);

	fprintf(stderr, "%s", buf);
	fflush(stderr);
	wm_message_box("Fatal error", buf, WM_MESSAGE_BOX_ERROR);
	debug_break();
}

}

bool penumbra_assert_fail(const char* expr, const char* file, int line)
{
	char buf[512];
	stbsp_snprintf(buf, (int)sizeof(buf), "Assertion failed: %s, file %s, line %d\n", expr, file, line);
	fprintf(stderr, "%s", buf);
	fflush(stderr);
	penumbra::wm_message_box("Fatal error", buf, penumbra::WM_MESSAGE_BOX_ERROR);
	return true;
}
