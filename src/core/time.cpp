#include <penumbra/base.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

namespace penumbra
{

#if defined(_WIN32)
static u64 g_qpc_freq = 0;
	
u64 time_ns()
{
	if(g_qpc_freq == 0) {
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		g_qpc_frec = (u64)freq.QuadPart;
	}

	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	u64 ticks = (u64)now.QuadPart;

	u64 sec = ticks / g_qpc_freq;
	u64 rem = ticks % g_qpc_freq;
	return sec * 1000000000ull + (rem * 1000000000ull) / g_qpc_freq;
}

#else

u64 time_ns()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

#endif

}
