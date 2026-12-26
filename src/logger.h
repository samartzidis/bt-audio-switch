#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <memory>
#include <memory.h>

#include "globals.h" // globals::format_string(), used by dbg_print

// Logging macros
//
#if !defined(NDEBUG) // DEBUG
    #define dbg_print(...) \
        ( logger::instance().log(LOG_DEBUG, __FILE__, __LINE__, globals::format_string(__VA_ARGS__).c_str()) )
#else // RELEASE
    #define dbg_print(...) 
#endif


#define LOG_ERR 3
#define LOG_INFO 6 
#define LOG_DEBUG 7

class logger
{
public:
	static logger& instance();	

	void log(const int priority, const char* const file, const int line, const char* const msg);

protected:
	logger();
	~logger();
};