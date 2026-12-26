#include "logger.h"

#include <cstdio>

#include "globals.h"

logger& logger::instance()
{
    static logger inst;
    return inst;
}

logger::logger()
{
}

logger::~logger()
{
}

void logger::log(const int priority, const char* const file, const int line, const char* const msg)
{
    const char* str_p = "LOG";
    switch (priority)
    {
    case LOG_DEBUG:
        str_p = "LOG_DEBUG"; break;
    case LOG_INFO:
        str_p = "LOG_INFO"; break;
    case LOG_ERR:
        str_p = "LOG_ERR"; break;
    default:
        break;
    }

    printf("%s|(%s:%d)|%s", str_p, file, line, msg);
}
