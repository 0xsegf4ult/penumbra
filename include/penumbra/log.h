#pragma once

#include <penumbra/base.h>

namespace penumbra {

enum LogLevel : u8 { LOG_TRACE, LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR, LOG_RAW };

struct LogEntry {
	LogLevel level;
	u32 offset;
	u16 len;
};

#if defined(__GNUC__) || defined(__clang__)
#define LOG_PRINTF_ATTR(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define LOG_PRINTF_ATTR(fmt_idx, arg_idx)
#endif

void log_init(Arena* arena);
void log_shutdown();
void log_set_min_level(LogLevel min_level);

void log_write(LogLevel lvl, const char* file, s32 line, const char* fmt, ...) LOG_PRINTF_ATTR(4, 5);
void log_print(const char* fmt, ...) LOG_PRINTF_ATTR(1, 2);
void log_print_str(String text);

u32 log_get_entry_count();
LogEntry log_get_entry(u32 index);
String log_get_entry_text(LogEntry entry);
void log_clear_ring();

#if defined(NDEBUG)
#define log_trace(...) ((void)0)
#define log_debug(...) ((void)0)
#else
#define log_trace(...)  penumbra::log_write(penumbra::LOG_TRACE,  __FILE__, __LINE__, __VA_ARGS__)
#define log_debug(...)  penumbra::log_write(penumbra::LOG_DEBUG,  __FILE__, __LINE__, __VA_ARGS__)
#endif

#define log_info(...)  penumbra::log_write(penumbra::LOG_INFO,  __FILE__, __LINE__, __VA_ARGS__)
#define log_warn(...)  penumbra::log_write(penumbra::LOG_WARN,  __FILE__, __LINE__, __VA_ARGS__)
#define log_error(...) penumbra::log_write(penumbra::LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)

}
