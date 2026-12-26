#pragma once

#include <string>
#include <string_view>

#if defined(_MSC_VER)
	#define DEBUG_BREAK() __debugbreak()
#elif defined(__clang__) || defined(__GNUC__)
	#define DEBUG_BREAK() __builtin_trap()
#else
	#include <csignal>
	#define DEBUG_BREAK() std::raise(SIGTRAP)
#endif

namespace penumbra
{

[[noreturn]] void panic(std::string_view message);
bool report_assert_fail(std::string_view expr, std::string_view file, int line);

}

#ifndef NDEBUG
	#define PENUMBRA_ASSERT(expr) \
		do { \
			if (!expr) { \
				if(penumbra::report_assert_fail(#expr, __FILE__, __LINE__)) { \
					DEBUG_BREAK(); \
				} \
			} \
		} while (0)
#else
	#define PENUMBRA_ASSERT(expr) ((void)0)
#endif
