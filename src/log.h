#pragma once

// Writes "XPParticles: <message>\n" to X-Plane's Log.txt (printf-style).
void xppLog(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
