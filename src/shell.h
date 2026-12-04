/*
 * Command line handling, and the entry in File Explorer's right-click menu.
 */
#ifndef SHELL_H
#define SHELL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define SHELL_MENU_TEXT L"What's using this?"

/* Only these keys are ever created or deleted: one for files, one for folders. */
#define SHELL_MENU_KEY        L"Software\\Classes\\*\\shell\\WinHandlesPopup.FindUsage"
#define SHELL_FOLDER_MENU_KEY L"Software\\Classes\\Directory\\shell\\WinHandlesPopup.FindUsage"

typedef enum ShellAction
{
    SHELL_OPEN,
    SHELL_REGISTER,
    SHELL_UNREGISTER,
    SHELL_INVALID
} ShellAction;

typedef struct ShellArgs
{
    ShellAction  action;
    const WCHAR *text; /* text or, if exact is set, a file path. NULL: do not search yet */
    const WCHAR *type;
    BOOL exact;
    BOOL matchCase;
    BOOL folder;       /* with exact: the path is a folder (--folder) */
    BOOL window;       /* open the full window, not the popup (--window) */
} ShellArgs;

/* The strings in the result point into argv. */
ShellArgs Shell_ParseArgs(int argc, WCHAR **argv);

/* The reverse of Shell_ParseArgs for SHELL_OPEN, without the program name.
 * Release the result with free(). Returns NULL if out of memory. */
WCHAR *Shell_FormatArgs(const ShellArgs *args);

/* root is HKEY_CURRENT_USER, except in the tests. These return Win32 error
 * codes. Removing an entry that does not exist succeeds. Both the file and
 * the folder entries are added and removed together. */
DWORD Shell_AddMenu(HKEY root, const WCHAR *programPath);
DWORD Shell_RemoveMenu(HKEY root);
BOOL  Shell_HasMenu(HKEY root);       /* the file entry */
BOOL  Shell_HasFolderMenu(HKEY root); /* added in a later version */

#endif
