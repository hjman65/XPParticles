#include "log.h"

#include "XPLMUtilities.h"

#include <cstdarg>
#include <cstdio>

void xppLog(const char* fmt, ...)
{
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    char line[1100];
    std::snprintf(line, sizeof(line), "XPParticles: %s\n", msg);
    XPLMDebugString(line);
}
