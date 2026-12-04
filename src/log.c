/*
 * The activity log. See log.h.
 */
#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define LOG_MAX 500

static WCHAR *g_entries[LOG_MAX];
static size_t g_count;

void Log_Add(const WCHAR *format, ...)
{
    WCHAR text[1024];
    SYSTEMTIME now;
    va_list args;
    size_t used;

    GetLocalTime(&now);
    swprintf_s(text, ARRAYSIZE(text), L"%02u:%02u:%02u  ", now.wHour, now.wMinute, now.wSecond);
    used = wcslen(text);

    va_start(args, format);
    _vsnwprintf_s(text + used, ARRAYSIZE(text) - used, _TRUNCATE, format, args);
    va_end(args);

    /* The oldest entry makes way once the log is full. */
    if (g_count == LOG_MAX)
    {
        free(g_entries[0]);
        memmove(g_entries, g_entries + 1, (LOG_MAX - 1) * sizeof(*g_entries));
        g_count--;
    }
    if ((g_entries[g_count] = _wcsdup(text)) != NULL)
        g_count++;
}

size_t Log_Count(void)
{
    return g_count;
}

const WCHAR *Log_Get(size_t index)
{
    return index < g_count ? g_entries[index] : L"";
}

void Log_Free(void)
{
    size_t i;

    for (i = 0; i < g_count; i++)
        free(g_entries[i]);
    g_count = 0;
}
