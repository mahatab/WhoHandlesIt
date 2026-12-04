/*
 * Settings, kept for the current Windows account under
 * HKEY_CURRENT_USER\Software\WinHandlesPopup.
 */
#ifndef SETTINGS_H
#define SETTINGS_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define SETTINGS_KEY    L"Software\\WinHandlesPopup"
#define RECENT_MAX      8
#define RECENT_LENGTH   260

typedef struct RecentSearch
{
    WCHAR text[RECENT_LENGTH];
    BOOL  path; /* an exact file or folder */
} RecentSearch;

DWORD Settings_GetInt(const WCHAR *name, DWORD fallback);
void  Settings_SetInt(const WCHAR *name, DWORD value);

/* Only succeeds if the stored value is exactly size bytes. */
BOOL  Settings_GetBinary(const WCHAR *name, void *data, DWORD size);
void  Settings_SetBinary(const WCHAR *name, const void *data, DWORD size);

/* Newest first. Returns how many were filled in. */
int   Settings_GetRecent(RecentSearch *items, int max);
void  Settings_AddRecent(const WCHAR *text, BOOL path);

#endif
