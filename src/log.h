/*
 * What was done in this session, for the activity list and the report.
 */
#ifndef LOG_H
#define LOG_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* Adds "14:02:11  <text>". Formatted like printf. */
void Log_Add(const WCHAR *format, ...);

size_t Log_Count(void);
const WCHAR *Log_Get(size_t index); /* oldest first, with the time */

void Log_Free(void);

#endif
