#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstring>

// Ring-less host logging stub; the macros keep the device signatures so the
// production call sites compile unchanged.
inline void logPrintf(const char* level, const char* origin, const char* format, ...);
inline void logVPrintf(const char* level, const char* origin, const char* format, ...)
    __attribute__((format(printf, 3, 4)));
inline void logPrintf(const char* level, const char* origin, const char* format, ...) {
  fprintf(stderr, "[%s %s] ", level, origin);
  va_list ap;
  va_start(ap, format);
  vfprintf(stderr, format, ap);
  va_end(ap);
  fputc(10, stderr);
}

#define LOG_ERR(origin, format, ...) logPrintf("ERR", origin, format "\n", ##__VA_ARGS__)
#define LOG_INF(origin, format, ...) logPrintf("INF", origin, format "\n", ##__VA_ARGS__)
#define LOG_DBG(origin, format, ...) logPrintf("DBG", origin, format "\n", ##__VA_ARGS__)
