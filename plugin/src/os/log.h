#pragma once

// ConstellationOS log: one line per call into PhoneTest.log (or stdout in UiPreview), set once at startup.
// This file does not use CommonLibSF.
namespace OS
{
	using LogFn = void (*)(const char* a_message);
	void SetLog(LogFn a_log);
	void Log(const char* a_fmt, ...);  // printf format, 512 characters at most
}
