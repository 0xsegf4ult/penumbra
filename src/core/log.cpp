#include <penumbra/log.h>
#include <penumbra/base.h>

#include <stdio.h>
#include <stdarg.h>
#include <time.h>


#define STB_SPRINTF_IMPLEMENTATION
#include <stb_sprintf.h>

namespace penumbra
{

static constexpr u32 LOG_TEXT_RING_CAP  = 64 * 1024; // 64 KB circular text storage
static constexpr u32 LOG_ENTRY_RING_CAP = 1024;      // Up to 1,024 retained console lines
static constexpr u32 LOG_MAX_LINE_LEN   = 1024;

struct LogState {
	LogLevel min_level = LOG_DEBUG;

	char text_ring[LOG_TEXT_RING_CAP];
	u32 text_head = 0;

	LogEntry entries[LOG_ENTRY_RING_CAP];
	u32 entry_head = 0;
	u32 entry_count = 0;
};

static LogState* g_log = nullptr;

static const char* level_tag(LogLevel lvl) 
{
    switch (lvl) {
        case LOG_TRACE: return "TRACE";
        case LOG_DEBUG: return "DEBUG";
        case LOG_INFO:  return "INFO ";
        case LOG_WARN:  return "WARN ";
        case LOG_ERROR: return "ERROR";
	case LOG_RAW:   return "";
    }
    return "?????";
}
static const char* base_filename(const char* path) 
{
    if (!path) return "";
    const char* last = path;
    for (const char* p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            last = p + 1;
        }
    }
    return last;
}

static void ring_push_line(LogLevel lvl, const char* line, u32 len) 
{
    if (len == 0) return;
    if (len >= LOG_TEXT_RING_CAP) {
        len = LOG_TEXT_RING_CAP - 1;
    }

    // Wrap cleanly to offset 0 so every String slice stays contiguous in memory
    if (g_log->text_head + len + 1 > LOG_TEXT_RING_CAP) {
        g_log->text_head = 0;
    }

    u32 write_offset = g_log->text_head;
    memcpy(g_log->text_ring + write_offset, line, len);
    g_log->text_ring[write_offset + len] = '\0';
    g_log->text_head = write_offset + len + 1;

    // Invalidate any older entries whose bytes were overwritten by the wrap/advance
    while (g_log->entry_count > 0) {
        u32 oldest_idx = (g_log->entry_head + LOG_ENTRY_RING_CAP - g_log->entry_count) % LOG_ENTRY_RING_CAP;
        LogEntry oldest = g_log->entries[oldest_idx];
        u32 oldest_end = oldest.offset + oldest.len + 1;
        u32 new_end    = write_offset + len + 1;

        bool overlaps = (write_offset < oldest_end) && (new_end > oldest.offset);
        if (overlaps) {
            g_log->entry_count--;
        } else {
            break;
        }
    }

    g_log->entries[g_log->entry_head] = LogEntry{lvl, write_offset, static_cast<u16>(len)};
    g_log->entry_head = (g_log->entry_head + 1) % LOG_ENTRY_RING_CAP;
    if (g_log->entry_count < LOG_ENTRY_RING_CAP) {
        g_log->entry_count++;
    }
}

void log_init(Arena* arena) 
{
	g_log = arena_push<LogState>(arena);
}

void log_shutdown() 
{
}

void log_set_min_level(LogLevel min_level) 
{
    g_log->min_level = min_level;
}

void log_write(LogLevel lvl, const char* file, s32 line, const char* fmt, ...) 
{
    if (lvl < g_log->min_level) return;

    // Timestamp (HH:MM:SS)
    time_t now = time(nullptr);
    struct tm tm_buf;
#if defined(_WIN32)
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif

    char buf[LOG_MAX_LINE_LEN];
    s32 prefix_len = 0;
   
    if(lvl != LOG_INFO) {
    	prefix_len = stbsp_snprintf(
		buf, sizeof(buf),
		"[%02d:%02d:%02d] [%s] %s:%d: ",
		tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
		level_tag(lvl), base_filename(file), line
    	);
    } else {
	prefix_len = stbsp_snprintf(
		buf, sizeof(buf),
		"[%02d:%02d:%02d] [%s] ",
		tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
		level_tag(lvl)
	);
    }

    if (prefix_len < 0) prefix_len = 0;
    if (prefix_len >= static_cast<s32>(sizeof(buf) - 2)) {
        prefix_len = static_cast<s32>(sizeof(buf) - 2);
    }

    va_list args;
    va_start(args, fmt);
    s32 msg_len = stbsp_vsnprintf(buf + prefix_len, sizeof(buf) - static_cast<usize>(prefix_len) - 1, fmt, args);
    va_end(args);

    u32 total_len = static_cast<u32>(prefix_len);
    if (msg_len > 0) {
        u32 avail = static_cast<u32>(sizeof(buf)) - total_len - 2;
        total_len += (static_cast<u32>(msg_len) < avail) ? static_cast<u32>(msg_len) : avail;
    }

    // Store clean line (without trailing newline) in the ImGui console ring
    ring_push_line(lvl, buf, total_len);

    // Append newline for console/file output
    buf[total_len]     = '\n';
    buf[total_len + 1] = '\0';

    FILE* out = (lvl >= LOG_WARN) ? stderr : stdout;
    fwrite(buf, 1, total_len + 1, out);
    if (lvl >= LOG_ERROR) {
        fflush(out);
    }
}

void log_print_str(String text)
{
	ring_push_line(LOG_RAW, text.data, text.len);
	fwrite(text.data, 1, text.len, stdout);
}

void log_print(const char* fmt, ...)
{
	char buf[LOG_MAX_LINE_LEN];

	va_list args;
	va_start(args, fmt);
	s32 msg_len = stbsp_vsnprintf(buf, sizeof(buf) - 1, fmt, args);
	va_end(args);

	u32 total_len = 0;
	if(msg_len > 0) {
		u32 avail = static_cast<u32>(sizeof(buf)) - 1;
		total_len += (static_cast<u32>(msg_len) < avail) ? static_cast<u32>(msg_len) : avail;
	}

	ring_push_line(LOG_RAW, buf, total_len);
	buf[total_len] = '\0';

	fwrite(buf, 1, total_len + 1, stdout);
}

u32 log_get_entry_count() 
{
    return g_log->entry_count;
}

LogEntry log_get_entry(u32 index) 
{
    PENUMBRA_ASSERT(index < g_log->entry_count);
    u32 slot = (g_log->entry_head + LOG_ENTRY_RING_CAP - g_log->entry_count + index) % LOG_ENTRY_RING_CAP;
    return g_log->entries[slot];
}

String log_get_entry_text(LogEntry entry) 
{
    return String{g_log->text_ring + entry.offset, entry.len};
}

void log_clear_ring() 
{
    g_log->text_head   = 0;
    g_log->entry_head  = 0;
    g_log->entry_count = 0;
}

}
