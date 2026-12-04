/*
 * Checking whether a file is free, and what to do with it once it is.
 * The actions go through Windows' own file operations, so that they can be
 * undone with Ctrl+Z in File Explorer, and so that Windows asks about
 * conflicts as usual.
 */
#ifndef FILES_H
#define FILES_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef enum FileState
{
    FS_FREE,    /* nothing has it open for reading, writing or deleting */
    FS_IN_USE,
    FS_GONE,    /* it no longer exists */
    FS_UNKNOWN  /* it could not be checked, for example no permission */
} FileState;

/* Opens it for a moment, sharing nothing. Folders only report FS_GONE or
 * FS_UNKNOWN: what is inside them has to be searched for. */
FileState Files_Probe(const WCHAR *path, BOOL folder);

/* These return an HRESULT, and S_FALSE if it was cancelled. */
HRESULT Files_Recycle(HWND owner, const WCHAR *path);
HRESULT Files_Rename(HWND owner, const WCHAR *path, const WCHAR *newName);
HRESULT Files_Move(HWND owner, const WCHAR *path, const WCHAR *folder);

BOOL Files_PickFolder(HWND owner, WCHAR *folder, size_t length);

/* Needs admin rights. Folders must be empty by then. */
DWORD Files_DeleteOnRestart(const WCHAR *path);

void Files_OpenRecycleBin(void);

/* The file or folder name, without the path. */
const WCHAR *Files_Name(const WCHAR *path);

#endif
