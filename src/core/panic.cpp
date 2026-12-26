#include <penumbra/log.hpp>
#include <penumbra/window.hpp>

#include <format>
#include <string>
#include <exception>

namespace penumbra
{

[[noreturn]] void panic(std::string_view message)
{
	// string_view might point to non null terminated data 
	std::string msg{message};
	log::critical(message);
	wm_message_box("Fatal error", msg.c_str(), WM_MESSAGE_BOX_ERROR);
	std::terminate();		
}

bool report_assert_fail(std::string_view expr, std::string_view file, int line)
{
	auto msg = std::format("Assertion failed: {}, file {}, line {}\n", expr, file, line);
	log::critical(msg);
	wm_message_box("Fatal error", msg.c_str(), WM_MESSAGE_BOX_ERROR);
	return true;
}

}
