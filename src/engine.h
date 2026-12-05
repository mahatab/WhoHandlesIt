/*
 * Find Handles or DLLs - search engine (no UI dependencies).
 *
 * Derived from System Informer (SystemInformer/findobj.c, phlib/hndlinfo.c,
 * phlib/nativemodule.c). Copyright (c) 2022 Winsider Seminars & Solutions, Inc.
 * MIT license, see LICENSE.txt.
 */
#ifndef ENGINE_H
#define ENGINE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifndef _WIN64
#error Build this for a 64-bit target: a 32-bit process cannot inspect 64-bit ones.
#endif

/* HandleAttributes bits reported by the kernel. */
#define FIND_ATTR_PROTECT_CLOSE 0x1
#define FIND_ATTR_INHERIT       0x2

/* Returned by Find_CloseHandle when the handle no longer refers to the object
 * that was found (process exited, PID or handle value reused, ...). */
#define FIND_ERROR_STALE ERROR_REVISION_MISMATCH

/* Reasons for not ending a process. Bit 29 marks application-defined codes. */
#define FIND_ERROR_BLOCKED   0x20000001 /* critical, unverifiable, or this app */
#define FIND_ERROR_SHELL     0x20000002 /* the desktop and taskbar */
#define FIND_ERROR_NO_WINDOW 0x20000003 /* nothing to send a close request to */
#define FIND_ERROR_BUSY      0x20000004 /* a dialog is open in the app */

typedef enum FindKind
{
    FIND_HANDLE, /* an open handle */
    FIND_MODULE, /* a DLL/EXE in the loader list, or a kernel driver */
    FIND_MAPPED  /* a file or image mapped without the loader */
} FindKind;

typedef struct FindResult
{
    FindKind  kind;
    DWORD     pid;
    ULONGLONG processCreateTime;
    ULONG_PTR handle;       /* handle value, or base address for modules */
    ULONG_PTR object;       /* kernel address; 0 when Windows hides it */
    ULONG     access;
    ULONG     attributes;   /* FIND_ATTR_* */
    WCHAR    *processName;
    WCHAR    *typeName;
    WCHAR    *name;         /* friendly name (C:\..., HKLM\..., ...) */
    WCHAR    *originalName; /* native name; may be empty, never NULL */
} FindResult;

typedef struct FindOptions
{
    const WCHAR *text; /* NULL or empty: match everything */
    const WCHAR *type; /* NULL: every type. "File" also covers DLLs/mapped files */
    BOOL matchCase;
    const WCHAR *path; /* if set, find only this file; text and matchCase are ignored */
    BOOL folder;       /* with path: a folder, and everything inside it */
} FindOptions;

typedef struct FindSearch FindSearch;

/* Enables SeDebugPrivilege if the token holds it (i.e. when elevated). */
BOOL Find_EnableDebugPrivilege(void);

/* Returns a sorted array of object type names; release with Find_FreeTypes. */
WCHAR **Find_GetTypes(size_t *count);
void Find_FreeTypes(WCHAR **types, size_t count);

/* Starts a background search. If notify is set, message is posted to it on
 * completion, with the search as lParam; Find_Wait may still need a moment.
 * Returns NULL on failure (see GetLastError). */
FindSearch *Find_Start(const FindOptions *options, HWND notify, UINT message);
void   Find_Cancel(FindSearch *search);
BOOL   Find_Wait(FindSearch *search, DWORD milliseconds);
void   Find_Free(FindSearch *search); /* cancels and waits first */

/* Results can be read while the search is running. They are owned by the
 * search, and are stable until Find_Free. */
size_t Find_Count(FindSearch *search);
const FindResult *Find_Get(FindSearch *search, size_t index);

DWORD Find_Error(FindSearch *search);        /* Win32 error; valid when done */
LONG  Find_TimeoutCount(FindSearch *search); /* handles skipped as they hung */

/* TRUE unless the process is known not to be critical to Windows. */
BOOL Find_IsCriticalProcess(const FindResult *result);

/* Closes a handle inside its owning process, after checking that it is still
 * the one that was found. Returns a Win32 error code. */
DWORD Find_CloseHandle(const FindResult *result);

/* The functions below first check that the PID still belongs to the process
 * that was found, and that ending it is allowed. They return Win32 error codes
 * or FIND_ERROR_*. */
DWORD Find_CanEndProcess(const FindResult *result);

/* Whether the process can be asked to exit right now: ERROR_SUCCESS if it has a
 * main window, FIND_ERROR_NO_WINDOW if it has none, FIND_ERROR_BUSY if one has
 * a dialog open. Does not check the PID; use after Find_CanEndProcess. */
DWORD Find_WindowState(DWORD pid);

/* Asks the process to close its windows, and never forces it. On success,
 * *process can be waited on, and must be closed by the caller. */
DWORD Find_RequestExit(const FindResult *result, HANDLE *process);

/* Terminates the process. Returns WAIT_TIMEOUT if it has not ended yet. */
DWORD Find_ForceExit(const FindResult *result);

#endif
