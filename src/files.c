/*
 * File checks and actions. See files.h.
 */
#define COBJMACROS
#include "files.h"

#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdlib.h>
#include <wchar.h>

const WCHAR *Files_Name(const WCHAR *path)
{
    const WCHAR *name = path, *p;
    size_t length = wcslen(path);

    /* "C:\Docs\" is named "Docs". */
    for (p = path; *p; p++)
    {
        if ((*p == L'\\' || *p == L'/') && (size_t)(p - path) + 1 < length)
            name = p + 1;
    }
    return name;
}

static WCHAR *LongPath(const WCHAR *path)
{
    size_t size = wcslen(path) + 16;
    WCHAR *full = malloc(size * sizeof(WCHAR));

    if (!full)
        return NULL;
    if (iswalpha(path[0]) && path[1] == L':' && path[2] == L'\\')
        swprintf_s(full, size, L"\\\\?\\%s", path);
    else if (path[0] == L'\\' && path[1] == L'\\' && path[2] != L'?' && path[2] != L'.')
        swprintf_s(full, size, L"\\\\?\\UNC\\%s", path + 2);
    else
        wcscpy_s(full, size, path);
    return full;
}

FileState Files_Probe(const WCHAR *path, BOOL folder)
{
    WCHAR *full = LongPath(path);
    HANDLE file;
    DWORD error, attributes;

    if (!full)
        return FS_UNKNOWN;

    attributes = GetFileAttributesW(full);
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        error = GetLastError();
        free(full);
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? FS_GONE
                                                                              : FS_UNKNOWN;
    }
    if (folder || (attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        free(full);
        return FS_UNKNOWN;
    }

    /* Sharing nothing fails while anyone has it open for reading, writing or
     * deleting. Attribute-only access does not count, and does not stop it
     * being deleted either. It is closed straight away. */
    file = CreateFileW(full, DELETE | FILE_READ_ATTRIBUTES, 0, NULL, OPEN_EXISTING, 0, NULL);
    error = GetLastError();
    free(full);

    if (file != INVALID_HANDLE_VALUE)
    {
        CloseHandle(file);
        return FS_FREE;
    }
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION ||
        error == ERROR_USER_MAPPED_FILE)
        return FS_IN_USE;
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return FS_GONE;
    return FS_UNKNOWN;
}

static HRESULT Run(HWND owner, DWORD flags, const WCHAR *path, int kind, const WCHAR *argument)
{
    IFileOperation *operation = NULL;
    IShellItem *item = NULL, *target = NULL;
    BOOL aborted = FALSE;
    HRESULT result;

    result = CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation,
                              (void **)&operation);
    if (SUCCEEDED(result))
        result = IFileOperation_SetOwnerWindow(operation, owner);
    if (SUCCEEDED(result))
        result = IFileOperation_SetOperationFlags(operation, flags);
    if (SUCCEEDED(result))
        result = SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item);

    if (SUCCEEDED(result))
    {
        switch (kind)
        {
        case 0:
            result = IFileOperation_DeleteItem(operation, item, NULL);
            break;
        case 1:
            result = IFileOperation_RenameItem(operation, item, argument, NULL);
            break;
        default:
            result = SHCreateItemFromParsingName(argument, NULL, &IID_IShellItem, (void **)&target);
            if (SUCCEEDED(result))
                result = IFileOperation_MoveItem(operation, item, target, NULL, NULL);
            break;
        }
    }

    if (SUCCEEDED(result))
        result = IFileOperation_PerformOperations(operation);
    if (SUCCEEDED(result) && SUCCEEDED(IFileOperation_GetAnyOperationsAborted(operation, &aborted)) &&
        aborted)
        result = S_FALSE;

    if (target)
        IShellItem_Release(target);
    if (item)
        IShellItem_Release(item);
    if (operation)
        IFileOperation_Release(operation);
    return result;
}

HRESULT Files_Recycle(HWND owner, const WCHAR *path)
{
    /* Windows warns, even so, if it can't go to the Recycle Bin. */
    return Run(owner, FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION |
                      FOF_WANTNUKEWARNING | FOFX_EARLYFAILURE, path, 0, NULL);
}

HRESULT Files_Rename(HWND owner, const WCHAR *path, const WCHAR *newName)
{
    return Run(owner, FOF_ALLOWUNDO | FOFX_EARLYFAILURE, path, 1, newName);
}

HRESULT Files_Move(HWND owner, const WCHAR *path, const WCHAR *folder)
{
    return Run(owner, FOF_ALLOWUNDO | FOFX_EARLYFAILURE, path, 2, folder);
}

BOOL Files_PickFolder(HWND owner, WCHAR *folder, size_t length)
{
    IFileOpenDialog *dialog = NULL;
    IShellItem *item = NULL;
    WCHAR *path = NULL;
    FILEOPENDIALOGOPTIONS options = 0;
    BOOL ok = FALSE;

    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog,
                                (void **)&dialog)))
        return FALSE;

    IFileOpenDialog_GetOptions(dialog, &options);
    IFileOpenDialog_SetOptions(dialog, options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                       FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(dialog, L"Move it to");
    IFileOpenDialog_SetOkButtonLabel(dialog, L"Move here");

    if (SUCCEEDED(IFileOpenDialog_Show(dialog, owner)) &&
        SUCCEEDED(IFileOpenDialog_GetResult(dialog, &item)) &&
        SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path)))
    {
        ok = wcslen(path) < length;
        if (ok)
            wcscpy_s(folder, length, path);
        CoTaskMemFree(path);
    }

    if (item)
        IShellItem_Release(item);
    IFileOpenDialog_Release(dialog);
    return ok;
}

DWORD Files_DeleteOnRestart(const WCHAR *path)
{
    WCHAR *full = LongPath(path);
    DWORD error = ERROR_SUCCESS;

    if (!full)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (!MoveFileExW(full, NULL, MOVEFILE_DELAY_UNTIL_REBOOT))
        error = GetLastError();
    free(full);
    return error;
}

void Files_OpenRecycleBin(void)
{
    ShellExecuteW(NULL, L"open", L"shell:RecycleBinFolder", NULL, NULL, SW_SHOWNORMAL);
}
