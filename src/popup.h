/*
 * The unlock popup: which apps are using a file or folder, the safest way to
 * free it, and what to do with it once it is free.
 */
#ifndef POPUP_H
#define POPUP_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef struct PopupHost
{
    /* "Show all handles": open the full window for this path. */
    void (*showAll)(const WCHAR *path, BOOL folder);
    /* A popup closed. */
    void (*closed)(void);
} PopupHost;

void Popup_SetHost(const PopupHost *host);

/* Opens a popup near the mouse. Returns NULL if it could not be created. */
HWND Popup_Open(const WCHAR *path, BOOL folder);

/* For the message loop: Tab, Enter and Esc in popups. */
BOOL Popup_IsDialogMessage(MSG *message);

int Popup_Count(void);

#endif
