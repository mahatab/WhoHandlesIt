/*
 * What is selected in File Explorer, for the global shortcut.
 */
#ifndef EXPLORER_H
#define EXPLORER_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* The first item selected in the File Explorer window (or tab) that is in
 * front, or on the desktop. FALSE if nothing is selected there. */
BOOL Explorer_GetSelection(HWND foreground, WCHAR *path, size_t length, BOOL *folder);

#endif
