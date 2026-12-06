/*
 * Setup for WhoHandlesIt. It installs the app for the current Windows
 * account only, so it never needs admin rights, and removes it again.
 *
 *   WhoHandlesIt-Setup.exe                 install, with a window
 *   WhoHandlesIt-Setup.exe /S              install silently, with the defaults
 *   WhoHandlesIt-Setup.exe /dir <folder>   install somewhere else
 *   Uninstall.exe /uninstall [/S]             remove it
 *
 * The app is stored in this file as a resource (IDR_PAYLOAD), so the one
 * signed file carries both. Setup copies itself next to the app as
 * Uninstall.exe. To remove the folder it runs from, the uninstaller first
 * copies itself to the temporary folder, and runs from there.
 *
 * Only these are created, and removed: the app's folder and the three files in
 * it (the app, Uninstall.exe and LICENSE.txt), the right-click entries, the
 * Start menu and desktop shortcuts, and the entry in Settings > Apps >
 * Installed apps. The app's own settings are
 * removed only if asked.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "resource.h"
#include "shell.h"
#include "ui.h"
#include "version.h"

#define SETUP_CLASS    L"WhoHandlesIt.Setup"
#define PRODUCT        L"WhoHandlesIt"
#define APP_EXE        L"WhoHandlesIt.exe"
#define UNINSTALL_EXE  L"Uninstall.exe"
#define LICENSE_TXT    L"LICENSE.txt"
#define SHORTCUT_NAME  L"WhoHandlesIt.lnk"
#define UNINSTALL_KEY  L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\WhoHandlesIt"
#define SETTINGS_KEY   L"Software\\WhoHandlesIt"
#define VERSION_W      VER_WIDE(VER_TEXT)

#define WIDTH          520 /* client area, in DIPs */
#define PAD            28
#define BUTTON_HEIGHT  32
#define FOOTER_HEIGHT  68
#define STEP_HEIGHT    36
#define MAX_STEPS      6

#define IDC_LINK       300
#define IDC_OPT_MENU   301
#define IDC_OPT_START  302
#define IDC_OPT_DESK   303
#define IDC_OPT_KEEP   304

#define TIMER_PULSE    1
#define WM_SETUP_STEP  (WM_APP + 1) /* wParam: the step now running */
#define WM_SETUP_DONE  (WM_APP + 2) /* wParam: a Win32 error code */

#define PROP_UNDER     L"WhoHandlesIt.Under"
#define UNDER_PAGE     0
#define UNDER_CARD     1
#define UNDER_FOOTER   2

typedef enum State { ST_READY, ST_WORKING, ST_DONE, ST_FAILED } State;

typedef struct Setup
{
    HWND  window;
    BOOL  uninstall, silent, elevated, update;
    WCHAR dir[MAX_PATH];        /* where the app is, or will be */
    WCHAR oldVersion[32];       /* of the copy already there */
    BOOL  menu, start, desktop; /* install choices */
    BOOL  removeSettings;       /* uninstall choice */
    State state;
    int   step, stepCount;
    const WCHAR *steps[MAX_STEPS];
    WCHAR error[512];
    int   pulse;
    HWND  primary, secondary, link;
    HWND  options[4];
    int   optionCount;
    RECT  card, footer;
} Setup;

static Setup g;

#define S(value) Ui_Scale(g.window, value)

/* ------------------------------------------------------------------------ */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------ */

static BOOL IsElevated(void)
{
    HANDLE token;
    TOKEN_ELEVATION elevation = { 0 };
    DWORD size = sizeof(elevation);
    BOOL result = FALSE;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    {
        if (GetTokenInformation(token, TokenElevation, &elevation, size, &size))
            result = elevation.TokenIsElevated != 0;
        CloseHandle(token);
    }
    return result;
}

static void Join(WCHAR *out, size_t length, const WCHAR *folder, const WCHAR *name)
{
    _snwprintf_s(out, length, _TRUNCATE, L"%s\\%s", folder, name);
}

static BOOL KnownFolder(REFKNOWNFOLDERID id, WCHAR *out, size_t length)
{
    PWSTR path = NULL;
    BOOL ok = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, NULL, &path));

    if (ok)
        wcsncpy_s(out, length, path, _TRUNCATE);
    CoTaskMemFree(path);
    return ok;
}

static void ErrorText(DWORD error, WCHAR *out, size_t length)
{
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
                             error, 0, out, (DWORD)length, NULL);

    while (n && (out[n - 1] == L'\r' || out[n - 1] == L'\n' || out[n - 1] == L' '))
        out[--n] = 0;
    if (!n)
        _snwprintf_s(out, length, _TRUNCATE, L"Error %lu.", error);
}

static void Fail(const WCHAR *what, DWORD error)
{
    WCHAR reason[256];

    ErrorText(error, reason, ARRAYSIZE(reason));
    _snwprintf_s(g.error, ARRAYSIZE(g.error), _TRUNCATE, L"%s\n\n%s (error %lu)", what, reason, error);
}

/* The folder of an earlier install, from its entry in Installed apps. */
static void FindEarlierInstall(void)
{
    WCHAR dir[MAX_PATH], exe[MAX_PATH];
    DWORD size = sizeof(dir);

    if (RegGetValueW(HKEY_CURRENT_USER, UNINSTALL_KEY, L"InstallLocation", RRF_RT_REG_SZ, NULL,
                     dir, &size) != ERROR_SUCCESS || !dir[0])
        return;
    Join(exe, ARRAYSIZE(exe), dir, APP_EXE);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES)
        return;
    wcscpy_s(g.dir, ARRAYSIZE(g.dir), dir);
    g.update = TRUE;
    size = sizeof(g.oldVersion);
    RegGetValueW(HKEY_CURRENT_USER, UNINSTALL_KEY, L"DisplayVersion", RRF_RT_REG_SZ, NULL,
                 g.oldVersion, &size);
}

static void DefaultFolder(void)
{
    WCHAR programs[MAX_PATH];

    if (!KnownFolder(&FOLDERID_UserProgramFiles, programs, ARRAYSIZE(programs)))
    {
        /* %LOCALAPPDATA%\Programs */
        if (!KnownFolder(&FOLDERID_LocalAppData, programs, ARRAYSIZE(programs)))
            programs[0] = 0;
        else
            wcscat_s(programs, ARRAYSIZE(programs), L"\\Programs");
    }
    Join(g.dir, ARRAYSIZE(g.dir), programs, PRODUCT);
}

/* ------------------------------------------------------------------------ */
/* Closing a running copy                                                     */
/* ------------------------------------------------------------------------ */

typedef struct Running
{
    DWORD  ids[16];
    HANDLE processes[16];
    int    count;
} Running;

/* Copies of the app, or of the uninstaller, started from the folder. */
static void FindRunning(Running *r)
{
    WCHAR app[MAX_PATH], uninstall[MAX_PATH];
    PROCESSENTRY32W entry = { sizeof(entry) };
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);

    ZeroMemory(r, sizeof(*r));
    if (snapshot == INVALID_HANDLE_VALUE)
        return;
    Join(app, ARRAYSIZE(app), g.dir, APP_EXE);
    Join(uninstall, ARRAYSIZE(uninstall), g.dir, UNINSTALL_EXE);
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            HANDLE process;
            WCHAR path[MAX_PATH];
            DWORD length = ARRAYSIZE(path);

            if (entry.th32ProcessID == GetCurrentProcessId() || r->count == ARRAYSIZE(r->ids) ||
                (_wcsicmp(entry.szExeFile, APP_EXE) != 0 && _wcsicmp(entry.szExeFile, UNINSTALL_EXE) != 0))
                continue;
            process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE,
                                  FALSE, entry.th32ProcessID);
            if (!process)
                continue;
            if (QueryFullProcessImageNameW(process, 0, path, &length) &&
                (_wcsicmp(path, app) == 0 || _wcsicmp(path, uninstall) == 0))
            {
                r->ids[r->count] = entry.th32ProcessID;
                r->processes[r->count++] = process;
            }
            else
            {
                CloseHandle(process);
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

static void FreeRunning(Running *r)
{
    for (int i = 0; i < r->count; i++)
        CloseHandle(r->processes[i]);
    r->count = 0;
}

static BOOL CALLBACK CloseWindowsOf(HWND window, LPARAM parameter)
{
    DWORD id = 0;

    GetWindowThreadProcessId(window, &id);
    if (id == (DWORD)parameter)
        PostMessageW(window, WM_CLOSE, 0, 0);
    return TRUE;
}

/* Asks each copy to close, then ends any still running after a few seconds.
 * The app keeps nothing that could be lost: its settings are saved as they
 * change. */
static void CloseRunning(void)
{
    Running r;

    FindRunning(&r);
    for (int i = 0; i < r.count; i++)
        EnumWindows(CloseWindowsOf, (LPARAM)r.ids[i]);
    for (int i = 0; i < r.count; i++)
    {
        if (WaitForSingleObject(r.processes[i], 3000) != WAIT_OBJECT_0)
        {
            TerminateProcess(r.processes[i], 0);
            WaitForSingleObject(r.processes[i], 5000);
        }
    }
    FreeRunning(&r);
}

/* ------------------------------------------------------------------------ */
/* Installing                                                                */
/* ------------------------------------------------------------------------ */

/* Writes next to the target, then swaps it in, retrying for a moment in case
 * an antivirus scanner still has the old file open. */
static DWORD ReplaceFile2(const WCHAR *target, const void *data, DWORD size, const WCHAR *source)
{
    WCHAR temporary[MAX_PATH + 8];
    DWORD error = ERROR_SUCCESS;

    _snwprintf_s(temporary, ARRAYSIZE(temporary), _TRUNCATE, L"%s.new", target);
    if (source)
    {
        if (!CopyFileW(source, temporary, FALSE))
            return GetLastError();
    }
    else
    {
        HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD written = 0;

        if (file == INVALID_HANDLE_VALUE)
            return GetLastError();
        if (!WriteFile(file, data, size, &written, NULL) || written != size || !FlushFileBuffers(file))
            error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
        CloseHandle(file);
        if (error)
        {
            DeleteFileW(temporary);
            return error;
        }
    }

    for (int tries = 0; tries < 20; tries++)
    {
        if (MoveFileExW(temporary, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return ERROR_SUCCESS;
        error = GetLastError();
        Sleep(250);
    }
    DeleteFileW(temporary);
    return error;
}

static HRESULT MakeShortcut(const WCHAR *link, const WCHAR *target, const WCHAR *folder)
{
    IShellLinkW *shortcut = NULL;
    IPersistFile *file = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                  (void **)&shortcut);

    if (FAILED(hr))
        return hr;
    IShellLinkW_SetPath(shortcut, target);
    IShellLinkW_SetWorkingDirectory(shortcut, folder);
    IShellLinkW_SetDescription(shortcut, L"Find out what's using a file, and free it");
    IShellLinkW_SetIconLocation(shortcut, target, 0);
    hr = IShellLinkW_QueryInterface(shortcut, &IID_IPersistFile, (void **)&file);
    if (SUCCEEDED(hr))
    {
        hr = IPersistFile_Save(file, link, TRUE);
        IPersistFile_Release(file);
    }
    IShellLinkW_Release(shortcut);
    return hr;
}

static void ShortcutPath(REFKNOWNFOLDERID where, WCHAR *out, size_t length)
{
    WCHAR folder[MAX_PATH];

    out[0] = 0;
    if (KnownFolder(where, folder, ARRAYSIZE(folder)))
        Join(out, length, folder, SHORTCUT_NAME);
}

static void SetText(HKEY key, const WCHAR *name, const WCHAR *value)
{
    RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, (DWORD)((wcslen(value) + 1) * sizeof(WCHAR)));
}

static void SetNumber(HKEY key, const WCHAR *name, DWORD value)
{
    RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
}

static DWORD AddToInstalledApps(const WCHAR *app, const WCHAR *uninstaller, DWORD kilobytes)
{
    HKEY key;
    WCHAR text[MAX_PATH * 2], date[16];
    SYSTEMTIME now;
    DWORD error = RegCreateKeyExW(HKEY_CURRENT_USER, UNINSTALL_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL,
                                  &key, NULL);

    if (error != ERROR_SUCCESS)
        return error;
    SetText(key, L"DisplayName", PRODUCT);
    SetText(key, L"DisplayVersion", VERSION_W);
    SetText(key, L"Publisher", VER_WIDE(VER_PUBLISHER));
    SetText(key, L"Comments", L"Find out what's using a file, and free it.");
    SetText(key, L"URLInfoAbout", VER_WIDE(VER_HOMEPAGE));
    SetText(key, L"HelpLink", VER_WIDE(VER_HOMEPAGE));
    SetText(key, L"InstallLocation", g.dir);
    _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%s,0", app);
    SetText(key, L"DisplayIcon", text);
    _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"\"%s\" /uninstall", uninstaller);
    SetText(key, L"UninstallString", text);
    _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"\"%s\" /uninstall /S", uninstaller);
    SetText(key, L"QuietUninstallString", text);
    GetLocalTime(&now);
    _snwprintf_s(date, ARRAYSIZE(date), _TRUNCATE, L"%04u%02u%02u", now.wYear, now.wMonth, now.wDay);
    SetText(key, L"InstallDate", date);
    SetNumber(key, L"VersionMajor", VER_MAJOR);
    SetNumber(key, L"VersionMinor", VER_MINOR);
    SetNumber(key, L"EstimatedSize", kilobytes);
    SetNumber(key, L"NoModify", 1);
    SetNumber(key, L"NoRepair", 1);
    RegCloseKey(key);
    return ERROR_SUCCESS;
}

/* TRUE if the right-click entry runs a program in the install folder. */
static BOOL MenuIsOurs(void)
{
    WCHAR command[MAX_PATH * 2], app[MAX_PATH];
    DWORD size = sizeof(command);

    if (RegGetValueW(HKEY_CURRENT_USER, SHELL_MENU_KEY L"\\command", NULL, RRF_RT_REG_SZ, NULL,
                     command, &size) != ERROR_SUCCESS)
        return FALSE;
    Join(app, ARRAYSIZE(app), g.dir, APP_EXE);
    _wcslwr_s(command, ARRAYSIZE(command));
    _wcslwr_s(app, ARRAYSIZE(app));
    return wcsstr(command, app) != NULL;
}

static void Report(int step)
{
    if (g.window)
    {
        PostMessageW(g.window, WM_SETUP_STEP, (WPARAM)step, 0);
        Sleep(180); /* long enough to see each step */
    }
}

static DWORD Install(void)
{
    WCHAR app[MAX_PATH], uninstaller[MAX_PATH], self[MAX_PATH], link[MAX_PATH];
    HRSRC resource = FindResourceW(NULL, MAKEINTRESOURCEW(IDR_PAYLOAD), RT_RCDATA);
    HGLOBAL loaded = resource ? LoadResource(NULL, resource) : NULL;
    const void *data = loaded ? LockResource(loaded) : NULL;
    DWORD size = resource ? SizeofResource(NULL, resource) : 0, error;
    HRESULT hr;

    if (!data || !size)
    {
        Fail(L"This copy of setup is damaged. Download it again.", ERROR_RESOURCE_DATA_NOT_FOUND);
        return ERROR_RESOURCE_DATA_NOT_FOUND;
    }
    Join(app, ARRAYSIZE(app), g.dir, APP_EXE);
    Join(uninstaller, ARRAYSIZE(uninstaller), g.dir, UNINSTALL_EXE);

    Report(0);
    CloseRunning();

    Report(1);
    error = SHCreateDirectoryExW(NULL, g.dir, NULL);
    if (error != ERROR_SUCCESS && error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS)
    {
        Fail(L"The app's folder couldn't be created.", error);
        return error;
    }
    if ((error = ReplaceFile2(app, data, size, NULL)) != ERROR_SUCCESS)
    {
        Fail(L"The app couldn't be copied.", error);
        return error;
    }
    GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
    if (_wcsicmp(self, uninstaller) != 0 &&
        (error = ReplaceFile2(uninstaller, NULL, 0, self)) != ERROR_SUCCESS)
    {
        Fail(L"The uninstaller couldn't be copied.", error);
        return error;
    }
    {
        HRSRC text = FindResourceW(NULL, MAKEINTRESOURCEW(IDR_LICENSE), RT_RCDATA);
        HGLOBAL textLoaded = text ? LoadResource(NULL, text) : NULL;
        const void *textData = textLoaded ? LockResource(textLoaded) : NULL;
        WCHAR license[MAX_PATH];

        Join(license, ARRAYSIZE(license), g.dir, LICENSE_TXT);
        if (textData && (error = ReplaceFile2(license, textData, SizeofResource(NULL, text), NULL)) != ERROR_SUCCESS)
        {
            Fail(L"The license couldn't be copied.", error);
            return error;
        }
    }

    Report(2);
    if (g.menu)
        error = Shell_AddMenu(HKEY_CURRENT_USER, app);
    else
        error = MenuIsOurs() ? Shell_RemoveMenu(HKEY_CURRENT_USER) : ERROR_SUCCESS;
    if (error != ERROR_SUCCESS)
    {
        Fail(L"The right-click entry couldn't be changed.", error);
        return error;
    }

    Report(3);
    ShortcutPath(&FOLDERID_Programs, link, ARRAYSIZE(link));
    if (link[0])
    {
        if (g.start)
        {
            if (FAILED(hr = MakeShortcut(link, app, g.dir)))
            {
                Fail(L"The Start menu shortcut couldn't be made.", (DWORD)hr);
                return (DWORD)hr;
            }
        }
        else
        {
            DeleteFileW(link);
        }
    }
    ShortcutPath(&FOLDERID_Desktop, link, ARRAYSIZE(link));
    if (link[0])
    {
        if (g.desktop)
            MakeShortcut(link, app, g.dir);
        else if (g.update)
            DeleteFileW(link); /* turned off: on a new install, there is none of ours */
    }

    Report(4);
    {
        WIN32_FILE_ATTRIBUTE_DATA a = { 0 }, b = { 0 };
        DWORD kilobytes;

        GetFileAttributesExW(app, GetFileExInfoStandard, &a);
        GetFileAttributesExW(uninstaller, GetFileExInfoStandard, &b);
        kilobytes = (a.nFileSizeLow + b.nFileSizeLow) / 1024;
        if ((error = AddToInstalledApps(app, uninstaller, kilobytes)) != ERROR_SUCCESS)
        {
            Fail(L"It couldn't be added to Installed apps.", error);
            return error;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ERROR_SUCCESS;
}

/* ------------------------------------------------------------------------ */
/* Uninstalling                                                              */
/* ------------------------------------------------------------------------ */

static DWORD Uninstall(void)
{
    WCHAR path[MAX_PATH + 8];
    DWORD error = ERROR_SUCCESS;

    Report(0);
    CloseRunning();

    Report(1);
    if (MenuIsOurs())
        Shell_RemoveMenu(HKEY_CURRENT_USER);

    Report(2);
    ShortcutPath(&FOLDERID_Programs, path, ARRAYSIZE(path));
    if (path[0])
        DeleteFileW(path);
    ShortcutPath(&FOLDERID_Desktop, path, ARRAYSIZE(path));
    if (path[0])
        DeleteFileW(path);
    if (g.removeSettings)
        RegDeleteTreeW(HKEY_CURRENT_USER, SETTINGS_KEY);

    Report(3);
    {
        static const WCHAR *files[] = { APP_EXE, UNINSTALL_EXE, LICENSE_TXT, APP_EXE L".new",
                                        UNINSTALL_EXE L".new", LICENSE_TXT L".new" };

        for (int i = 0; i < (int)ARRAYSIZE(files); i++)
        {
            Join(path, ARRAYSIZE(path), g.dir, files[i]);
            for (int tries = 0; tries < 20; tries++)
            {
                if (DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND)
                    break;
                error = GetLastError();
                Sleep(250);
            }
            if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
            {
                Fail(L"The app couldn't be deleted. Close it, and try again.", error);
                return error;
            }
        }
    }
    /* Only if empty: anything else in it was put there by someone else. */
    RemoveDirectoryW(g.dir);
    RegDeleteTreeW(HKEY_CURRENT_USER, UNINSTALL_KEY);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ERROR_SUCCESS;
}

/* The uninstaller can't delete itself, so it runs as a copy in the
 * temporary folder, which deletes itself shortly after it ends. */
static BOOL RunFromTemp(void)
{
    WCHAR self[MAX_PATH], temp[MAX_PATH], copy[MAX_PATH], command[MAX_PATH * 3];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;

    GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
    if (!GetTempPathW(ARRAYSIZE(temp), temp))
        return FALSE;
    _snwprintf_s(copy, ARRAYSIZE(copy), _TRUNCATE, L"%sWhoHandlesIt-Uninstall-%lu.exe", temp,
                 GetCurrentProcessId());
    if (!CopyFileW(self, copy, FALSE))
        return FALSE;
    _snwprintf_s(command, ARRAYSIZE(command), _TRUNCATE, L"\"%s\" /uninstall /temp /dir \"%s\"%s", copy,
                 g.dir, g.silent ? L" /S" : L"");
    if (!CreateProcessW(copy, command, NULL, NULL, FALSE, 0, NULL, temp, &startup, &process))
    {
        DeleteFileW(copy);
        return FALSE;
    }
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return TRUE;
}

static void DeleteSelfLater(void)
{
    WCHAR self[MAX_PATH], shell[MAX_PATH], command[MAX_PATH * 3];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;

    GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
    if (!GetSystemDirectoryW(shell, ARRAYSIZE(shell)))
        return;
    wcscat_s(shell, ARRAYSIZE(shell), L"\\cmd.exe");
    _snwprintf_s(command, ARRAYSIZE(command), _TRUNCATE,
                 L"\"%s\" /d /c ping -n 3 127.0.0.1 >nul & del /f /q \"%s\"", shell, self);
    if (CreateProcessW(shell, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process))
    {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

static DWORD WINAPI Work(void *parameter)
{
    DWORD error;

    (void)parameter;
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return 1;
    error = g.uninstall ? Uninstall() : Install();
    CoUninitialize();
    PostMessageW(g.window, WM_SETUP_DONE, error, 0);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Window                                                                    */
/* ------------------------------------------------------------------------ */

static HWND AddButton(int id, const WCHAR *text, UiVariant variant, DWORD style, int under)
{
    HWND button = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0,
                                  10, 10, g.window, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);

    if (button)
    {
        SendMessageW(button, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
        Ui_SetVariant(button, variant);
        SetPropW(button, PROP_UNDER, (HANDLE)(INT_PTR)under);
    }
    return button;
}

static void RemoveButton(HWND *button)
{
    if (*button)
    {
        RemovePropW(*button, PROP_UNDER);
        DestroyWindow(*button);
        *button = NULL;
    }
}

static int ClientHeight(void)
{
    if (g.uninstall)
        return 340;
    return 540;
}

static void Place(HWND control, int x, int y, int width, int height)
{
    SetWindowPos(control, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void Relayout(void)
{
    RECT client;
    int x, y, width;

    GetClientRect(g.window, &client);
    g.footer = client;
    g.footer.top = client.bottom - S(FOOTER_HEIGHT);

    /* Footer buttons, from the right */
    y = g.footer.top + (S(FOOTER_HEIGHT) - S(BUTTON_HEIGHT)) / 2;
    x = client.right - S(PAD);
    if (g.primary)
    {
        width = max(Ui_ButtonWidth(g.primary), S(96));
        x -= width;
        Place(g.primary, x, y, width, S(BUTTON_HEIGHT));
        x -= S(10);
    }
    if (g.secondary)
    {
        width = max(Ui_ButtonWidth(g.secondary), S(84));
        x -= width;
        Place(g.secondary, x, y, width, S(BUTTON_HEIGHT));
    }
    if (g.link)
        Place(g.link, S(PAD) - S(10), y, Ui_ButtonWidth(g.link), S(BUTTON_HEIGHT));

    /* The choices, in a card */
    SetRectEmpty(&g.card);
    if (g.optionCount && g.state == ST_READY)
    {
        int top = g.uninstall ? S(170) : S(292);

        SetRect(&g.card, S(PAD), top, client.right - S(PAD), top + S(8) * 2 + S(36) * g.optionCount);
        for (int i = 0; i < g.optionCount; i++)
            Place(g.options[i], g.card.left + S(14), g.card.top + S(8) + S(36) * i,
                  g.card.right - g.card.left - S(28), S(36));
    }
    InvalidateRect(g.window, NULL, FALSE);
}

static void Resize(void)
{
    RECT frame = { 0, 0, S(WIDTH), S(ClientHeight()) };
    UINT dpi = GetDpiForWindow(g.window);
    RECT window;

    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(g.window, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(g.window, GWL_EXSTYLE), dpi);
    GetWindowRect(g.window, &window);
    SetWindowPos(g.window, NULL, window.left, window.top, frame.right - frame.left,
                 frame.bottom - frame.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void ShowState(State state)
{
    g.state = state;
    RemoveButton(&g.primary);
    RemoveButton(&g.secondary);
    RemoveButton(&g.link);
    for (int i = 0; i < g.optionCount; i++)
        ShowWindow(g.options[i], state == ST_READY ? SW_SHOW : SW_HIDE);
    KillTimer(g.window, TIMER_PULSE);

    switch (state)
    {
    case ST_READY:
        if (g.uninstall)
        {
            g.secondary = AddButton(IDCANCEL, L"Cancel", UI_SECONDARY, BS_PUSHBUTTON | WS_GROUP, UNDER_FOOTER);
            g.primary = AddButton(IDOK, L"Uninstall", UI_DANGER, BS_PUSHBUTTON, UNDER_FOOTER);
        }
        else
        {
            if (g.update)
                g.link = AddButton(IDC_LINK, L"Uninstall", UI_LINK, BS_PUSHBUTTON | WS_GROUP, UNDER_FOOTER);
            g.secondary = AddButton(IDCANCEL, L"Cancel", UI_SECONDARY,
                                    BS_PUSHBUTTON | (g.update ? 0 : WS_GROUP), UNDER_FOOTER);
            g.primary = AddButton(IDOK, g.update ? L"Update" : L"Install", UI_PRIMARY, BS_DEFPUSHBUTTON,
                                  UNDER_FOOTER);
        }
        break;
    case ST_WORKING:
        g.step = -1;
        SetTimer(g.window, TIMER_PULSE, 30, NULL);
        break;
    case ST_DONE:
        if (g.uninstall)
        {
            g.primary = AddButton(IDCANCEL, L"Close", UI_PRIMARY, BS_DEFPUSHBUTTON | WS_GROUP, UNDER_FOOTER);
        }
        else
        {
            g.secondary = AddButton(IDCANCEL, L"Close", UI_SECONDARY, BS_PUSHBUTTON | WS_GROUP, UNDER_FOOTER);
            g.primary = AddButton(IDOK, L"Open WhoHandlesIt", UI_PRIMARY, BS_DEFPUSHBUTTON, UNDER_FOOTER);
        }
        break;
    case ST_FAILED:
        g.secondary = AddButton(IDCANCEL, L"Close", UI_SECONDARY, BS_PUSHBUTTON | WS_GROUP, UNDER_FOOTER);
        g.primary = AddButton(IDOK, L"Try again", UI_PRIMARY, BS_DEFPUSHBUTTON, UNDER_FOOTER);
        break;
    }
    Relayout();
    if (g.uninstall && state == ST_READY && g.secondary)
        SetFocus(g.secondary); /* the safe choice */
    else if (g.primary)
        SetFocus(g.primary);
}

static void Start(void)
{
    HANDLE thread;
    Running running;

    for (int i = 0; i < g.optionCount; i++)
    {
        BOOL on = SendMessageW(g.options[i], BM_GETCHECK, 0, 0) == BST_CHECKED;
        switch (GetDlgCtrlID(g.options[i]))
        {
        case IDC_OPT_MENU:  g.menu = on; break;
        case IDC_OPT_START: g.start = on; break;
        case IDC_OPT_DESK:  g.desktop = on; break;
        case IDC_OPT_KEEP:  g.removeSettings = !on; break;
        }
    }

    FindRunning(&running);
    if (running.count)
    {
        BOOL go = Ui_Confirm(g.window, L"WhoHandlesIt Setup",
                             L"WhoHandlesIt is running\n\nIt will be closed first. It saves its "
                             L"settings as they change, so nothing is lost.",
                             L"Close it", L"Cancel", FALSE);
        FreeRunning(&running);
        if (!go)
            return;
    }

    if (g.uninstall)
    {
        g.steps[0] = L"Closing WhoHandlesIt";
        g.steps[1] = L"Removing the right-click entry";
        g.steps[2] = g.removeSettings ? L"Removing shortcuts and settings" : L"Removing shortcuts";
        g.steps[3] = L"Removing the app";
        g.stepCount = 4;
    }
    else
    {
        g.steps[0] = g.update ? L"Closing the running copy" : L"Getting ready";
        g.steps[1] = g.update ? L"Updating the app" : L"Copying the app";
        g.steps[2] = g.menu ? L"Adding \x201CWhat's using this?\x201D to the right-click menu"
                            : L"Leaving out the right-click entry";
        g.steps[3] = L"Adding shortcuts";
        g.steps[4] = L"Adding it to Installed apps";
        g.stepCount = 5;
    }
    g.error[0] = 0;
    ShowState(ST_WORKING);
    thread = CreateThread(NULL, 0, Work, NULL, 0, NULL);
    if (thread)
        CloseHandle(thread);
    else
        PostMessageW(g.window, WM_SETUP_DONE, GetLastError(), 0);
}

static void OpenApp(void)
{
    WCHAR app[MAX_PATH];

    Join(app, ARRAYSIZE(app), g.dir, APP_EXE);
    ShellExecuteW(NULL, L"open", app, NULL, g.dir, SW_SHOWNORMAL);
}

static void StartUninstall(void)
{
    WCHAR uninstaller[MAX_PATH];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    WCHAR command[MAX_PATH + 32];

    Join(uninstaller, ARRAYSIZE(uninstaller), g.dir, UNINSTALL_EXE);
    _snwprintf_s(command, ARRAYSIZE(command), _TRUNCATE, L"\"%s\" /uninstall", uninstaller);
    if (CreateProcessW(uninstaller, command, NULL, NULL, FALSE, 0, NULL, g.dir, &startup, &process))
    {
        AllowSetForegroundWindow(process.dwProcessId);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        DestroyWindow(g.window);
    }
    else
    {
        Fail(L"The uninstaller couldn't be started.", GetLastError());
        Ui_Show(g.window, L"WhoHandlesIt Setup", g.error);
    }
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------ */

static void DrawBadge(HDC dc, RECT rect, const WCHAR *glyph, COLORREF tint, BOOL large)
{
    Ui_RoundRect(dc, &rect, S(large ? 14 : 8), Ui.highContrast ? Ui.background : Ui_Blend(tint, Ui.background, 16),
                 Ui.highContrast ? Ui.text : CLR_NONE);
    if (large)
    {
        HGDIOBJ old;
        LOGFONTW font;

        GetObjectW(UiFont.icon, sizeof(font), &font);
        font.lfHeight = -S(26);
        {
            HFONT big = CreateFontIndirectW(&font);
            old = SelectObject(dc, big);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, Ui.highContrast ? Ui.text : tint);
            DrawTextW(dc, glyph, -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, old);
            DeleteObject(big);
        }
    }
    else
    {
        Ui_Glyph(dc, glyph, rect, Ui.highContrast ? Ui.text : tint);
    }
}

static void DrawHeader(HDC dc, RECT client)
{
    RECT icon = { S(PAD), S(PAD), S(PAD) + S(56), S(PAD) + S(56) };
    RECT text = { icon.right + S(16), icon.top + S(2), client.right - S(PAD), icon.top + S(30) };
    WCHAR title[128], subtitle[MAX_PATH + 64];

    if (g.state == ST_DONE)
    {
        DrawBadge(dc, icon, UI_GLYPH_CHECK, Ui.green, TRUE);
    }
    else if (g.state == ST_FAILED)
    {
        DrawBadge(dc, icon, UI_GLYPH_INFO, Ui.error, TRUE);
    }
    else
    {
        HICON image = NULL;

        Ui_RoundRect(dc, &icon, S(14), Ui.highContrast ? Ui.background : Ui_Blend(Ui.accent, Ui.background, 12),
                     Ui.highContrast ? Ui.text : Ui_Blend(Ui.accent, Ui.background, 28));
        if (SUCCEEDED(LoadIconWithScaleDown(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), S(40), S(40), &image)))
        {
            DrawIconEx(dc, icon.left + S(8), icon.top + S(8), image, S(40), S(40), 0, NULL, DI_NORMAL);
            DestroyIcon(image);
        }
    }

    switch (g.state)
    {
    case ST_DONE:
        wcscpy_s(title, ARRAYSIZE(title), g.uninstall ? L"WhoHandlesIt was removed"
                                                      : g.update ? L"WhoHandlesIt is up to date"
                                                                 : L"WhoHandlesIt is ready");
        break;
    case ST_FAILED:
        wcscpy_s(title, ARRAYSIZE(title), L"Setup couldn't finish");
        break;
    case ST_WORKING:
        wcscpy_s(title, ARRAYSIZE(title), g.uninstall ? L"Uninstalling..." : g.update ? L"Updating..." : L"Installing...");
        break;
    default:
        wcscpy_s(title, ARRAYSIZE(title), g.uninstall ? L"Uninstall WhoHandlesIt" : L"WhoHandlesIt");
        break;
    }
    Ui_BrandText(dc, title, text, UiFont.title, Ui.text, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    /* A version pill after the title, on the first screen */
    if (g.state == ST_READY && !g.uninstall)
    {
        SIZE size;
        HGDIOBJ old = SelectObject(dc, UiFont.title);
        RECT pill;
        WCHAR version[32];

        GetTextExtentPoint32W(dc, title, (int)wcslen(title), &size);
        SelectObject(dc, old);
        _snwprintf_s(version, ARRAYSIZE(version), _TRUNCATE, L"v%s", VERSION_W);
        SetRect(&pill, text.left + size.cx + S(10), text.top + S(5), text.left + size.cx + S(10) + S(50),
                text.top + S(25));
        Ui_RoundRect(dc, &pill, S(10), Ui.highContrast ? Ui.background : Ui_Blend(Ui.accent, Ui.background, 14),
                     Ui.highContrast ? Ui.text : CLR_NONE);
        Ui_Text(dc, version, pill, UiFont.captionBold, Ui.highContrast ? Ui.text : Ui.accent,
                DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    }

    if (g.state == ST_FAILED)
        wcscpy_s(subtitle, ARRAYSIZE(subtitle), L"Nothing that was there before was lost.");
    else if (g.uninstall)
        _snwprintf_s(subtitle, ARRAYSIZE(subtitle), _TRUNCATE, L"Version %s \x00B7 %s",
                     g.oldVersion[0] ? g.oldVersion : VERSION_W, g.dir);
    else if (g.state == ST_DONE)
        _snwprintf_s(subtitle, ARRAYSIZE(subtitle), _TRUNCATE, L"Version %s \x00B7 %s", VERSION_W, g.dir);
    else if (g.update)
        _snwprintf_s(subtitle, ARRAYSIZE(subtitle), _TRUNCATE, L"Updates version %s to %s",
                     g.oldVersion[0] ? g.oldVersion : L"?", VERSION_W);
    else
        wcscpy_s(subtitle, ARRAYSIZE(subtitle), L"Find out what's using a file, and free it.");
    text.top = text.bottom;
    text.bottom = text.top + S(24);
    Ui_Text(dc, subtitle, text, UiFont.normal, Ui.textSecondary,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_PATH_ELLIPSIS);
}

static void DrawFeatures(HDC dc, RECT client)
{
    static const struct { const WCHAR *glyph, *title, *text; } features[] = {
        { UI_GLYPH_SEARCH, L"Right-click, then \x201CWhat's using this?\x201D",
          L"On any file or folder in File Explorer." },
        { UI_GLYPH_LOCK, L"See which apps have it, and free it safely",
          L"Real names and icons, with the gentlest fix first." },
        { UI_GLYPH_CHECK, L"Then rename, move or recycle it",
          L"It waits until nothing is using it, then does it for you." },
    };
    int y = S(112);

    for (int i = 0; i < (int)ARRAYSIZE(features); i++, y += S(56))
    {
        RECT badge = { S(PAD), y + S(4), S(PAD) + S(36), y + S(40) };
        RECT line = { badge.right + S(14), y + S(2), client.right - S(PAD), y + S(22) };

        DrawBadge(dc, badge, features[i].glyph, i == 2 ? Ui.green : Ui.accent, FALSE);
        Ui_Text(dc, features[i].title, line, UiFont.semibold, Ui.text, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        OffsetRect(&line, 0, S(20));
        Ui_Text(dc, features[i].text, line, UiFont.caption, Ui.textSecondary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
}

static void DrawSteps(HDC dc, RECT client)
{
    int y = g.uninstall ? S(116) : S(124);

    for (int i = 0; i < g.stepCount; i++, y += S(STEP_HEIGHT))
    {
        RECT dot = { S(PAD) + S(4), y + S(8), S(PAD) + S(24), y + S(28) };
        RECT line = { dot.right + S(14), y, client.right - S(PAD), y + S(STEP_HEIGHT) };
        BOOL done = i < g.step || g.state == ST_DONE, now = i == g.step && g.state == ST_WORKING;

        if (done)
        {
            Ui_RoundRect(dc, &dot, S(10), Ui.highContrast ? Ui.background : Ui_Blend(Ui.green, Ui.background, 18),
                         Ui.highContrast ? Ui.text : CLR_NONE);
            Ui_Glyph(dc, UI_GLYPH_CHECK, dot, Ui.highContrast ? Ui.text : Ui.green);
        }
        else if (now)
        {
            /* A ring that fills as it pulses */
            int grow = Ui_Animations() ? (g.pulse < 50 ? g.pulse : 100 - g.pulse) : 50;
            RECT inner = dot;

            Ui_RoundRect(dc, &dot, S(10), CLR_NONE, Ui.accent);
            InflateRect(&inner, -S(4) - MulDiv(S(3), 50 - grow, 50), -S(4) - MulDiv(S(3), 50 - grow, 50));
            Ui_RoundRect(dc, &inner, S(6), Ui.accent, CLR_NONE);
        }
        else
        {
            Ui_RoundRect(dc, &dot, S(10), CLR_NONE, Ui.borderStrong);
        }
        Ui_Text(dc, g.steps[i], line, now ? UiFont.semibold : UiFont.normal,
                done ? Ui.textSecondary : now ? Ui.text : Ui.textTertiary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
}

/* A picture of the File Explorer menu, with the new entry picked out. */
static void DrawMenuPicture(HDC dc, RECT client)
{
    static const WCHAR *items[] = { L"Open", L"Copy as path", NULL, L"What's using this?" };
    RECT text = { S(PAD), S(112), client.right - S(PAD), S(160) };
    RECT menu, shadow, row;
    int y;

    Ui_Text(dc, L"Right-click any file or folder, then choose \x201CWhat's using this?\x201D "
                L"On Windows 11, it's under Show more options.",
            text, UiFont.normal, Ui.textSecondary, DT_WORDBREAK | DT_NOPREFIX);

    SetRect(&menu, S(PAD) + S(56), S(180), S(PAD) + S(56) + S(280), S(180) + S(8) * 2 + S(34) * 3 + S(9));
    shadow = menu;
    OffsetRect(&shadow, 0, S(4));
    InflateRect(&shadow, S(2), S(2));
    if (!Ui.highContrast)
        Ui_RoundRect(dc, &shadow, S(UI_RADIUS_MEDIUM + 2), Ui_Blend(0, Ui.background, Ui.dark ? 40 : 10), CLR_NONE);
    Ui_RoundRect(dc, &menu, S(UI_RADIUS_MEDIUM), Ui.card, Ui.border);

    y = menu.top + S(8);
    for (int i = 0; i < (int)ARRAYSIZE(items); i++)
    {
        if (!items[i])
        {
            Ui_Line(dc, menu.left + S(12), y + S(4), menu.right - S(12), y + S(4), 1, Ui.border);
            y += S(9);
            continue;
        }
        SetRect(&row, menu.left + S(6), y, menu.right - S(6), y + S(34));
        if (i == (int)ARRAYSIZE(items) - 1)
        {
            RECT glyph = { row.left + S(8), row.top, row.left + S(32), row.bottom };

            Ui_RoundRect(dc, &row, S(UI_RADIUS_SMALL),
                         Ui.highContrast ? Ui.background : Ui_Blend(Ui.accent, Ui.card, 16),
                         Ui.highContrast ? Ui.text : CLR_NONE);
            Ui_Glyph(dc, UI_GLYPH_LOCK, glyph, Ui.highContrast ? Ui.text : Ui.accent);
            row.left += S(40);
            Ui_Text(dc, items[i], row, UiFont.semibold, Ui.highContrast ? Ui.text : Ui.accent,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        else
        {
            row.left += S(40);
            Ui_Text(dc, items[i], row, UiFont.normal, Ui.textTertiary, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        y += S(34);
    }

    /* A pointer on the entry */
    {
        POINT tip = { menu.right - S(64), menu.bottom - S(24) };
        POINT arrow[7] = {
            { tip.x, tip.y }, { tip.x, tip.y + S(17) }, { tip.x + S(4), tip.y + S(13) },
            { tip.x + S(7), tip.y + S(20) }, { tip.x + S(10), tip.y + S(19) },
            { tip.x + S(7), tip.y + S(12) }, { tip.x + S(12), tip.y + S(12) },
        };
        HPEN pen = CreatePen(PS_SOLID, max(1, S(1)), Ui.dark ? RGB(0, 0, 0) : RGB(255, 255, 255));
        HBRUSH brush = CreateSolidBrush(Ui.dark ? RGB(255, 255, 255) : RGB(0, 0, 0));
        HGDIOBJ oldPen = SelectObject(dc, pen), oldBrush = SelectObject(dc, brush);

        Polygon(dc, arrow, ARRAYSIZE(arrow));
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        DeleteObject(pen);
        DeleteObject(brush);
    }

    SetRect(&text, S(PAD), menu.bottom + S(28), client.right - S(PAD), menu.bottom + S(72));
    Ui_Text(dc, L"Or open WhoHandlesIt from the Start menu to search for any file, DLL or "
                L"registry key.",
            text, UiFont.caption, Ui.textTertiary, DT_WORDBREAK | DT_NOPREFIX);
}

static void Paint(void)
{
    PAINTSTRUCT paint;
    HDC screen = BeginPaint(g.window, &paint), dc;
    HBITMAP bitmap;
    HGDIOBJ old;
    RECT client;

    GetClientRect(g.window, &client);
    dc = CreateCompatibleDC(screen);
    bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
    old = SelectObject(dc, bitmap);

    SetDCBrushColor(dc, Ui.background);
    FillRect(dc, &client, GetStockObject(DC_BRUSH));

    /* A soft accent glow behind the header */
    if (!Ui.highContrast && g.state != ST_FAILED)
    {
        for (int i = 0; i < 24; i++)
        {
            RECT band = { 0, MulDiv(S(100), i, 24), client.right, MulDiv(S(100), i + 1, 24) };
            SetDCBrushColor(dc, Ui_Blend(g.state == ST_DONE ? Ui.green : Ui.accent, Ui.background,
                                         (24 - i) * 7 / 24));
            FillRect(dc, &band, GetStockObject(DC_BRUSH));
        }
    }

    DrawHeader(dc, client);

    if (g.state == ST_READY)
    {
        if (!g.uninstall)
        {
            RECT rect = { S(PAD), 0, client.right - S(PAD), 0 };

            DrawFeatures(dc, client);
            rect.top = g.card.bottom + S(12);
            rect.bottom = rect.top + S(18);
            Ui_Text(dc, g.elevated ? L"Setup is running as admin, so it installs for that account. "
                                     L"Run it normally to install for yourself."
                                   : L"Installs for you only. No admin rights needed.",
                    rect, UiFont.caption, g.elevated ? Ui.error : Ui.textTertiary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            OffsetRect(&rect, 0, S(18));
            Ui_Text(dc, g.dir, rect, UiFont.caption, Ui.textTertiary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_PATH_ELLIPSIS);
        }
        else
        {
            RECT rect = { S(PAD), S(112), client.right - S(PAD), S(160) };

            Ui_Text(dc, L"This removes the app, its right-click entry and its shortcuts. Files you "
                        L"renamed, moved or recycled with it stay as they are.",
                    rect, UiFont.normal, Ui.textSecondary, DT_WORDBREAK | DT_NOPREFIX);
        }
        if (!IsRectEmpty(&g.card))
            Ui_RoundRect(dc, &g.card, S(UI_RADIUS_MEDIUM), Ui.card, Ui.border);
    }
    else if (g.state == ST_WORKING || (g.state == ST_DONE && g.uninstall))
    {
        DrawSteps(dc, client);
    }
    else if (g.state == ST_DONE)
    {
        DrawMenuPicture(dc, client);
    }
    else if (g.state == ST_FAILED)
    {
        RECT rect = { S(PAD), S(112), client.right - S(PAD), g.footer.top - S(16) };
        RECT box = rect;

        box.bottom = box.top + S(150);
        Ui_RoundRect(dc, &box, S(UI_RADIUS_MEDIUM), Ui.card, Ui.border);
        InflateRect(&box, -S(16), -S(14));
        Ui_Text(dc, g.error, box, UiFont.normal, Ui.text, DT_WORDBREAK | DT_NOPREFIX);
    }

    /* Footer */
    SetDCBrushColor(dc, Ui.secondary);
    FillRect(dc, &g.footer, GetStockObject(DC_BRUSH));
    Ui_Line(dc, 0, g.footer.top, client.right, g.footer.top, 1, Ui.border);
    if (g.state == ST_READY && !g.update && !g.uninstall)
    {
        RECT rect = { S(PAD), g.footer.top, client.right / 2, g.footer.bottom };
        Ui_Text(dc, L"Free and open source \x00B7 MIT", rect, UiFont.caption, Ui.textTertiary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    else if (g.state == ST_WORKING)
    {
        /* A moving bar along the top of the footer */
        RECT track = { 0, g.footer.top, client.right, g.footer.top + S(2) };
        int span = client.right / 3;
        RECT bar = track;

        if (Ui_Animations())
        {
            bar.left = -span + ((client.right + span) * g.pulse) / 100;
            bar.right = bar.left + span;
        }
        SetDCBrushColor(dc, Ui.accent);
        FillRect(dc, &bar, GetStockObject(DC_BRUSH));
    }

    BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(g.window, &paint);
}

static void AddOption(int id, const WCHAR *text, BOOL on, BOOL enabled)
{
    HWND button = AddButton(id, text, UI_SECONDARY, BS_AUTOCHECKBOX | (g.optionCount == 0 ? WS_GROUP : 0),
                            UNDER_CARD);

    SendMessageW(button, WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    SendMessageW(button, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(button, enabled);
    g.options[g.optionCount++] = button;
}

static LRESULT CALLBACK SetupProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_CREATE:
        {
            HICON icon;

            g.window = window;
            Ui_LoadFonts(GetDpiForWindow(window));
            Ui_ThemeTitleBar(window, Ui.background);
            if (SUCCEEDED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &icon)))
                SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)icon);
            if (SUCCEEDED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_LARGE, &icon)))
                SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)icon);

            if (g.uninstall)
            {
                AddOption(IDC_OPT_KEEP, L"Keep my settings and recent searches", FALSE, TRUE);
            }
            else
            {
                AddOption(IDC_OPT_MENU, L"Add \x201CWhat's using this?\x201D to the right-click menu",
                          g.update ? g.menu : !g.elevated, !g.elevated);
                AddOption(IDC_OPT_START, L"Add to the Start menu", g.update ? g.start : TRUE, TRUE);
                AddOption(IDC_OPT_DESK, L"Add a desktop shortcut", g.update ? g.desktop : FALSE, TRUE);
            }
            Resize();
            ShowState(ST_READY);
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        Paint();
        return 0;

    case WM_CTLCOLORBTN:
        {
            INT_PTR under = (INT_PTR)GetPropW((HWND)lParam, PROP_UNDER);

            return Ui_ControlColor((HDC)wParam, Ui.text,
                                   under == UNDER_CARD ? Ui.card : under == UNDER_FOOTER ? Ui.secondary
                                                                                         : Ui.background);
        }

    case WM_NOTIFY:
        if (((const NMHDR *)lParam)->code == NM_CUSTOMDRAW)
            return Ui_DrawButton((const NMCUSTOMDRAW *)lParam);
        break;

    case WM_TIMER:
        if (wParam == TIMER_PULSE)
        {
            g.pulse = (g.pulse + 2) % 100;
            InvalidateRect(window, NULL, FALSE);
        }
        return 0;

    case WM_SETUP_STEP:
        g.step = (int)wParam;
        InvalidateRect(window, NULL, FALSE);
        return 0;

    case WM_SETUP_DONE:
        if (wParam == ERROR_SUCCESS)
        {
            g.step = g.stepCount;
            ShowState(ST_DONE);
        }
        else
        {
            if (!g.error[0])
                Fail(L"Something went wrong.", (DWORD)wParam);
            ShowState(ST_FAILED);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case IDOK:
            if (g.state == ST_READY || g.state == ST_FAILED)
            {
                if (g.state == ST_FAILED)
                    ShowState(ST_READY);
                else
                    Start();
            }
            else if (g.state == ST_DONE && !g.uninstall)
            {
                OpenApp();
                DestroyWindow(window);
            }
            break;
        case IDCANCEL:
            if (g.state != ST_WORKING)
                DestroyWindow(window);
            break;
        case IDC_LINK:
            if (g.state == ST_READY)
                StartUninstall();
            break;
        }
        return 0;

    case WM_CLOSE:
        if (g.state != ST_WORKING)
            DestroyWindow(window);
        return 0;

    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        Ui_LoadPalette();
        Ui_ThemeTitleBar(window, Ui.background);
        RedrawWindow(window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
        break;

    case WM_DPICHANGED:
        {
            const RECT *place = (const RECT *)lParam;

            Ui_LoadFonts(HIWORD(wParam));
            SetWindowPos(window, NULL, place->left, place->top, place->right - place->left,
                         place->bottom - place->top, SWP_NOZORDER | SWP_NOACTIVATE);
            for (int i = 0; i < g.optionCount; i++)
                SendMessageW(g.options[i], WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
            if (g.primary)
                SendMessageW(g.primary, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
            if (g.secondary)
                SendMessageW(g.secondary, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
            if (g.link)
                SendMessageW(g.link, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
            Relayout();
        }
        return 0;

    case WM_DESTROY:
        KillTimer(window, TIMER_PULSE);
        PostQuitMessage(g.state == ST_DONE ? 0 : g.state == ST_FAILED ? 1 : 2);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

/* ------------------------------------------------------------------------ */
/* Entry point                                                               */
/* ------------------------------------------------------------------------ */

/* The previous choices, so that an update keeps them. */
static void LoadPreviousChoices(void)
{
    WCHAR link[MAX_PATH];

    g.menu = MenuIsOurs();
    ShortcutPath(&FOLDERID_Programs, link, ARRAYSIZE(link));
    g.start = link[0] && GetFileAttributesW(link) != INVALID_FILE_ATTRIBUTES;
    ShortcutPath(&FOLDERID_Desktop, link, ARRAYSIZE(link));
    g.desktop = link[0] && GetFileAttributesW(link) != INVALID_FILE_ATTRIBUTES;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR commandLine, int show)
{
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_STANDARD_CLASSES };
    BOOL temp = FALSE;
    const WCHAR *dir = NULL;
    MSG message;
    int result;

    (void)previous;
    (void)commandLine;
    (void)show;

    for (int i = 1; i < __argc; i++)
    {
        const WCHAR *a = __wargv[i];

        if (_wcsicmp(a, L"/S") == 0 || _wcsicmp(a, L"/silent") == 0 || _wcsicmp(a, L"--silent") == 0)
            g.silent = TRUE;
        else if (_wcsicmp(a, L"/uninstall") == 0 || _wcsicmp(a, L"--uninstall") == 0)
            g.uninstall = TRUE;
        else if (_wcsicmp(a, L"/temp") == 0)
            temp = TRUE;
        else if ((_wcsicmp(a, L"/dir") == 0 || _wcsicmp(a, L"--dir") == 0) && i + 1 < __argc)
            dir = __wargv[++i];
    }

    g.elevated = IsElevated();
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return 1;

    if (g.uninstall)
    {
        WCHAR self[MAX_PATH];

        /* The folder the uninstaller is in, unless given */
        GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
        if (dir)
            GetFullPathNameW(dir, ARRAYSIZE(g.dir), g.dir, NULL);
        else
        {
            wcscpy_s(g.dir, ARRAYSIZE(g.dir), self);
            *wcsrchr(g.dir, L'\\') = 0;
        }
        {
            DWORD size = sizeof(g.oldVersion);
            RegGetValueW(HKEY_CURRENT_USER, UNINSTALL_KEY, L"DisplayVersion", RRF_RT_REG_SZ, NULL,
                         g.oldVersion, &size);
        }
        if (!temp)
        {
            /* Run as a copy, so that this file can be deleted. */
            result = RunFromTemp() ? 0 : 1;
            CoUninitialize();
            return result;
        }
        g.removeSettings = TRUE;
    }
    else
    {
        if (dir)
        {
            GetFullPathNameW(dir, ARRAYSIZE(g.dir), g.dir, NULL);
        }
        else
        {
            FindEarlierInstall();
            if (!g.update)
                DefaultFolder();
        }
        if (g.update)
            LoadPreviousChoices();
        else
        {
            g.menu = !g.elevated;
            g.start = TRUE;
        }
    }

    if (g.silent)
    {
        DWORD error = g.uninstall ? Uninstall() : Install();
        if (temp)
            DeleteSelfLater();
        CoUninitialize();
        return (int)error;
    }

    InitCommonControlsEx(&controls);
    if (!Ui_Start())
        return 1;
    {
        WNDCLASSEXW type = { sizeof(type) };
        MONITORINFO monitor = { sizeof(monitor) };
        POINT cursor;
        HWND window;
        int width, height;
        UINT dpi;

        type.lpfnWndProc = SetupProc;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(NULL, IDC_ARROW);
        type.lpszClassName = SETUP_CLASS;
        if (!RegisterClassExW(&type))
            return 1;

        /* Centered on the screen with the pointer */
        GetCursorPos(&cursor);
        GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &monitor);
        dpi = GetDpiForSystem();
        width = MulDiv(WIDTH + 16, (int)dpi, 96);
        height = MulDiv(ClientHeight() + 40, (int)dpi, 96);
        window = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_APPWINDOW, SETUP_CLASS,
                                 g.uninstall ? L"Uninstall WhoHandlesIt" : L"WhoHandlesIt Setup",
                                 WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                                 monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2,
                                 monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2,
                                 width, height, NULL, NULL, instance, NULL);
        if (!window)
            return 1;
        ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
    }

    while ((result = GetMessageW(&message, NULL, 0, 0)) > 0)
    {
        if (g.window && IsDialogMessageW(g.window, &message))
            continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    result = (int)message.wParam;

    Ui_Stop();
    if (temp)
        DeleteSelfLater();
    CoUninitialize();
    return result;
}

#undef S
