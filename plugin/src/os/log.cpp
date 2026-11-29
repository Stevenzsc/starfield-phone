#include "os/log.h"

#include <cstdarg>
#include <cstdio>

namespace
{
	OS::LogFn g_log = nullptr;
}

namespace OS
{
	void SetLog(LogFn a_log) { g_log = a_log; }

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}
}
