/*
 * Settings. See settings.h.
 */
#include "settings.h"

#include <stdlib.h>
#include <wchar.h>

DWORD Settings_GetInt(const WCHAR *name, DWORD fallback)
{
    DWORD value = 0, size = sizeof(value);

    if (RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, name, RRF_RT_REG_DWORD, NULL, &value,
                     &size) != ERROR_SUCCESS)
        return fallback;
    return value;
}

void Settings_SetInt(const WCHAR *name, DWORD value)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, SETTINGS_KEY, name, REG_DWORD, &value, sizeof(value));
}

BOOL Settings_GetBinary(const WCHAR *name, void *data, DWORD size)
{
    DWORD stored = size;
    BYTE *buffer = malloc(size + 1);
    BOOL ok;

    if (!buffer)
        return FALSE;
    /* One spare byte, so that a larger value is noticed. */
    stored = size + 1;
    ok = RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, name, RRF_RT_REG_BINARY, NULL, buffer,
                      &stored) == ERROR_SUCCESS && stored == size;
    if (ok)
        memcpy(data, buffer, size);
    free(buffer);
    return ok;
}

void Settings_SetBinary(const WCHAR *name, const void *data, DWORD size)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, SETTINGS_KEY, name, REG_BINARY, data, size);
}

/* Stored as REG_MULTI_SZ, each item starting with "p|" (a path) or "t|". */
int Settings_GetRecent(RecentSearch *items, int max)
{
    DWORD size = 0;
    WCHAR *list, *item;
    int count = 0;

    if (RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, L"Recent", RRF_RT_REG_MULTI_SZ, NULL, NULL,
                     &size) != ERROR_SUCCESS || size < sizeof(WCHAR) * 2)
        return 0;
    if ((list = calloc(size / sizeof(WCHAR) + 2, sizeof(WCHAR))) == NULL)
        return 0;

    if (RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, L"Recent", RRF_RT_REG_MULTI_SZ, NULL, list,
                     &size) == ERROR_SUCCESS)
    {
        for (item = list; *item && count < max; item += wcslen(item) + 1)
        {
            if ((item[0] != L'p' && item[0] != L't') || item[1] != L'|' || !item[2])
                continue;
            items[count].path = item[0] == L'p';
            wcsncpy_s(items[count].text, RECENT_LENGTH, item + 2, _TRUNCATE);
            count++;
        }
    }
    free(list);
    return count;
}

void Settings_AddRecent(const WCHAR *text, BOOL path)
{
    RecentSearch old[RECENT_MAX];
    WCHAR *list, *out;
    int count, i, kept = 0;

    if (!text[0] || wcslen(text) >= RECENT_LENGTH)
        return;

    count = Settings_GetRecent(old, RECENT_MAX);
    list = calloc((size_t)(RECENT_MAX * (RECENT_LENGTH + 3) + 1), sizeof(WCHAR));
    if (!list)
        return;

    out = list;
    swprintf_s(out, RECENT_LENGTH + 3, L"%c|%s", path ? L'p' : L't', text);
    out += wcslen(out) + 1;
    kept = 1;

    /* The same search moves to the top instead of appearing twice. */
    for (i = 0; i < count && kept < RECENT_MAX; i++)
    {
        if (old[i].path == path && _wcsicmp(old[i].text, text) == 0)
            continue;
        swprintf_s(out, RECENT_LENGTH + 3, L"%c|%s", old[i].path ? L'p' : L't', old[i].text);
        out += wcslen(out) + 1;
        kept++;
    }
    *out++ = 0;

    RegSetKeyValueW(HKEY_CURRENT_USER, SETTINGS_KEY, L"Recent", REG_MULTI_SZ, list,
                    (DWORD)((out - list) * sizeof(WCHAR)));
    free(list);
}
