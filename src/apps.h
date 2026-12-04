/*
 * What people know an app by: its name, icon, publisher and so on, and
 * restarting it with Windows Restart Manager.
 *
 * Everything here is for the UI thread, except where noted. Apps are kept
 * until the app exits, so pointers to them stay valid.
 */
#ifndef APPS_H
#define APPS_H

#include "engine.h"

typedef enum AppSign
{
    SIGN_UNKNOWN,
    SIGN_CHECKING,
    SIGN_SIGNED,
    SIGN_UNSIGNED,
    SIGN_FAILED     /* could not be checked */
} AppSign;

typedef struct AppInfo
{
    DWORD     pid;
    ULONGLONG createTime;
    WCHAR     name[128];        /* "Microsoft Word", "Windows Search" */
    WCHAR     company[128];     /* may be empty */
    WCHAR     exeName[128];     /* "WINWORD.EXE" */
    WCHAR     path[MAX_PATH * 2]; /* may be empty when it can't be read */
    DWORD     parentPid;
    WCHAR     parentName[128];  /* empty if the parent has ended */
    BOOL      service;          /* hosts at least one Windows service */
    BOOL      critical;         /* Find_IsCriticalProcess */
    BOOL      shell;            /* the desktop and taskbar (File Explorer) */
    DWORD     endError;         /* Find_CanEndProcess when it was first seen */

    /* App_LoadRestart */
    BOOL      restartLoaded;
    BOOL      restartable;      /* registered with Windows for restarting */

    /* App_CheckSignature, written by another thread: read sign first. */
    volatile LONG sign;         /* AppSign */
    WCHAR     signer[128];
} AppInfo;

/* Call before each search: reloads which processes host services, and
 * which processes started which. */
void App_Begin(void);

/* Finds or creates the app for a result's process. Never NULL, unless out
 * of memory. */
AppInfo *App_Get(const FindResult *r);

/* Asks Restart Manager which apps can be restarted. Can take a moment. */
void App_LoadRestart(AppInfo **apps, int count);

/* Restarts an app through Restart Manager: it is asked to close, and only if
 * it is registered to be started again. Blocks; returns a Win32 error code.
 * Safe on any thread. */
DWORD App_Restart(DWORD pid, ULONGLONG createTime);

/* The app's icon at this size, in pixels. Owned by the cache. */
HICON App_Icon(const AppInfo *app, int size);

/* The command line it was started with. FALSE if it can't be read. */
BOOL App_CommandLine(const AppInfo *app, WCHAR *text, size_t length);

/* Checks the file's digital signature on another thread, without going to
 * the internet, then posts message to window. */
void App_CheckSignature(AppInfo *app, HWND window, UINT message);

void App_Stop(void); /* frees the icons */

#endif
