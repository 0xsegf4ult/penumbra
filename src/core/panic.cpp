#include <penumbra/log.h>
#include <penumbra/window.hpp>

#include <stdio.h>
#include <format>
#include <string>
#include <exception>

namespace penumbra
{

[[noreturn]] void panic(std::string_view message)
{
	// string_view might point to non null terminated data 
	std::string msg{message};
	log_error("%s", msg.c_str());
	wm_message_box("Fatal error", msg.c_str(), WM_MESSAGE_BOX_ERROR);
	std::terminate();		
}


}

bool penumbra_assert_fail(const char* expr, const char* file, int line)
{
	auto msg = std::format("Assertion failed: {}, file {}, line {}\n", expr, file, line);
	log_error("%s", msg.c_str());
	penumbra::wm_message_box("Fatal error", msg.c_str(), penumbra::WM_MESSAGE_BOX_ERROR);
	return true;
}
