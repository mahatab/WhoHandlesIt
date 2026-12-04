/*
 * Plain-language descriptions of results. See describe.h.
 */
#include "describe.h"

#include <stdio.h>
#include <wchar.h>

#define STANDARD_ALL 0x001F0000 /* DELETE, READ_CONTROL, WRITE_DAC, WRITE_OWNER, SYNCHRONIZE */

static void Join(WCHAR *text, size_t length, const WCHAR **parts, int count)
{
    int i;

    text[0] = 0;
    for (i = 0; i < count; i++)
    {
        if (i)
            wcscat_s(text, length, i + 1 == count ? L" and " : L", ");
        /* Only the first word starts with a capital. */
        if (i == 0)
        {
            wcscat_s(text, length, parts[i]);
        }
        else
        {
            size_t used = wcslen(text);
            wcscat_s(text, length, parts[i]);
            if (used < length)
                text[used] = towlower(text[used]);
        }
    }
}

static void Describe(ULONG access, ULONG all, ULONG read, ULONG write, ULONG run,
                     const WCHAR *runWord, WCHAR *text, size_t length)
{
    const WCHAR *parts[4];
    int count = 0;

    if (all && (access & all) == all)
    {
        wcsncpy_s(text, length, L"Full control", _TRUNCATE);
        return;
    }
    if (access & read)
        parts[count++] = L"Read";
    if (access & write)
        parts[count++] = L"Write";
    if (run && (access & run))
        parts[count++] = runWord;
    if (access & DELETE)
        parts[count++] = L"Delete";

    if (count)
        Join(text, length, parts, count);
    else if (access & ~SYNCHRONIZE)
        wcsncpy_s(text, length, L"Limited", _TRUNCATE);
    else if (access)
        wcsncpy_s(text, length, L"Wait only", _TRUNCATE);
    else
        wcsncpy_s(text, length, L"None", _TRUNCATE);
}

void Describe_Access(const FindResult *r, WCHAR *text, size_t length)
{
    const WCHAR *type = r->typeName;
    ULONG access = r->access;

    if (!length)
        return;
    text[0] = 0;
    if (r->kind != FIND_HANDLE)
        return;

    if (wcscmp(type, L"File") == 0)
    {
        if ((access & (FILE_READ_DATA | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) == 0 &&
            (access & (FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES)))
            wcsncpy_s(text, length, L"Attributes only", _TRUNCATE);
        else
            Describe(access, FILE_ALL_ACCESS, FILE_READ_DATA, FILE_WRITE_DATA | FILE_APPEND_DATA,
                     FILE_EXECUTE, L"Run", text, length);
    }
    else if (wcscmp(type, L"Key") == 0)
    {
        Describe(access, KEY_ALL_ACCESS, KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS | KEY_NOTIFY,
                 KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_CREATE_LINK, 0, NULL, text, length);
    }
    else if (wcscmp(type, L"Section") == 0)
    {
        Describe(access, SECTION_ALL_ACCESS, SECTION_MAP_READ, SECTION_MAP_WRITE,
                 SECTION_MAP_EXECUTE, L"Run", text, length);
    }
    else if (wcscmp(type, L"Process") == 0)
    {
        if ((access & PROCESS_ALL_ACCESS) == PROCESS_ALL_ACCESS)
            wcsncpy_s(text, length, L"Full control", _TRUNCATE);
        else
            Describe(access, 0, PROCESS_VM_READ | PROCESS_QUERY_INFORMATION |
                                PROCESS_QUERY_LIMITED_INFORMATION,
                     PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_SET_INFORMATION,
                     PROCESS_TERMINATE, L"End", text, length);
    }
    else if (wcscmp(type, L"Thread") == 0)
    {
        if ((access & THREAD_ALL_ACCESS) == THREAD_ALL_ACCESS)
            wcsncpy_s(text, length, L"Full control", _TRUNCATE);
        else
            Describe(access, 0, THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION |
                                THREAD_GET_CONTEXT,
                     THREAD_SET_INFORMATION | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME,
                     THREAD_TERMINATE, L"End", text, length);
    }
    else if ((access & STANDARD_ALL) == STANDARD_ALL && (access & 0xFFFF))
    {
        wcsncpy_s(text, length, L"Full control", _TRUNCATE);
    }
    else
    {
        Describe(access, 0, 0, 0, 0, NULL, text, length);
    }
}

DescribeUse Describe_Use(const FindResult *r, BOOL folder)
{
    if (r->kind == FIND_MODULE)
        return USE_PROGRAM;
    if (r->kind == FIND_MAPPED)
        return wcscmp(r->typeName, L"Mapped file") == 0 ? USE_MAPPED : USE_PROGRAM;
    if (wcscmp(r->typeName, L"Section") == 0)
        return USE_MAPPED;
    if (wcscmp(r->typeName, L"File") != 0)
        return USE_NONE;
    if (folder)
        return USE_FOLDER;
    if (r->access & (FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | WRITE_DAC | WRITE_OWNER))
        return USE_EDIT;
    if (r->access & (FILE_READ_DATA | FILE_EXECUTE))
        return USE_READ;
    return USE_ATTRIBUTES;
}

const WCHAR *Describe_UseText(DescribeUse use, BOOL folder)
{
    switch (use)
    {
    case USE_PROGRAM:
        return folder ? L"Is running a program or DLL from this folder."
                      : L"Has it loaded as part of the program.";
    case USE_EDIT:
        return L"Has it open for editing.";
    case USE_MAPPED:
        return folder ? L"Has a file from this folder mapped into memory."
                      : L"Has it mapped into memory.";
    case USE_READ:
        return L"Has it open for reading.";
    case USE_FOLDER:
        return L"Has this folder, or something in it, open.";
    case USE_ATTRIBUTES:
        return L"Has it open, without reading or changing it.";
    default:
        return L"Is using it.";
    }
}

void Describe_Time(ULONGLONG fileTime, WCHAR *text, size_t length)
{
    FILETIME utc;
    SYSTEMTIME then, today, local;
    ULONGLONG days;

    if (!length)
        return;
    text[0] = 0;
    if (!fileTime)
        return;

    utc.dwLowDateTime = (DWORD)fileTime;
    utc.dwHighDateTime = (DWORD)(fileTime >> 32);
    if (!FileTimeToSystemTime(&utc, &then) || !SystemTimeToTzSpecificLocalTime(NULL, &then, &local))
        return;

    GetLocalTime(&today);
    {
        /* Whole days between the two local dates */
        SYSTEMTIME a = local, b = today;
        FILETIME fa, fb;
        ULONGLONG start, end;

        a.wHour = a.wMinute = a.wSecond = a.wMilliseconds = 0;
        b.wHour = b.wMinute = b.wSecond = b.wMilliseconds = 0;
        SystemTimeToFileTime(&a, &fa);
        SystemTimeToFileTime(&b, &fb);
        start = ((ULONGLONG)fa.dwHighDateTime << 32) | fa.dwLowDateTime;
        end = ((ULONGLONG)fb.dwHighDateTime << 32) | fb.dwLowDateTime;
        /* A start in the future, from a changed clock, gets the full date. */
        days = end >= start ? (end - start) / (10000000ULL * 86400) : 2;
    }

    if (days == 0)
        _snwprintf_s(text, length, _TRUNCATE, L"Today %02u:%02u", local.wHour, local.wMinute);
    else if (days == 1)
        _snwprintf_s(text, length, _TRUNCATE, L"Yesterday %02u:%02u", local.wHour, local.wMinute);
    else
    {
        static const WCHAR *months[] = { L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                         L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
        _snwprintf_s(text, length, _TRUNCATE, L"%u %s %u %02u:%02u", local.wDay,
                     months[(local.wMonth - 1) % 12], local.wYear, local.wHour, local.wMinute);
    }
}

void Describe_ShortName(const WCHAR *processName, WCHAR *text, size_t length)
{
    size_t used;

    if (!length)
        return;
    wcsncpy_s(text, length, processName, _TRUNCATE);
    used = wcslen(text);
    if (used > 4 && _wcsicmp(text + used - 4, L".exe") == 0)
        text[used - 4] = 0;
}
