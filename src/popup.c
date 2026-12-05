/*
 * The unlock popup. See popup.h.
 *
 * It searches for the file or folder, groups what it finds by app, and keeps
 * watching: a cheap check every second (files only), and a new search now
 * and then. Once nothing holds it, it does what was chosen under "When it's
 * free".
 */
#include "popup.h"
#include "apps.h"
#include "describe.h"
#include "engine.h"
#include "files.h"
#include "log.h"
#include "resource.h"
#include "shell.h"
#include "ui.h"

#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define POPUP_CLASS        L"WhoHandlesIt.Unlock"
#define POPUP_WIDTH        460
#define PAD                20
#define CARD_PAD           14
#define BUTTON_HEIGHT      32
#define CHIP_HEIGHT        30
#define MAX_SHOWN          4
#define MAX_HOLDERS        64

#define WM_POPUP_SEARCHED  (WM_APP + 20)
#define WM_POPUP_RESTARTED (WM_APP + 21)
#define WM_POPUP_TRAY      (WM_APP + 22)

#define TIMER_TICK         1  /* every second: the cheap check, and the clock */
#define TIMER_PULSE        2  /* animation */
#define TIMER_EXIT         3  /* waiting for an app to exit */

#define IDC_PRIMARY        100 /* + holder */
#define IDC_MORE           200 /* + holder */
#define IDC_THEN           300 /* + choice */
#define IDC_SHOWALL        400
#define IDC_POPUP_ELEVATE        401
#define IDC_POPUP_CLOSE          402
#define IDC_OPENBIN        403
#define IDC_OPENLOCATION   404
#define IDC_ATRESTART      405
#define IDC_POPUP_STOPWAIT       406

#define CMD_RESTART        501
#define CMD_EXIT           502
#define CMD_CLOSE_HANDLES  503
#define CMD_FORCE          504
#define CMD_COPY           505

#define PROP_UNDER         L"WhoHandlesIt.Under" /* which surface a button is on */

enum { UNDER_PAGE, UNDER_CARD, UNDER_FOOTER };
enum { THEN_TELL, THEN_RECYCLE, THEN_RENAME, THEN_MOVE, THEN_COUNT };

typedef enum PopupState
{
    ST_CHECKING,  /* the first search */
    ST_IN_USE,
    ST_HIDDEN,    /* in use, but no app could be found */
    ST_FREE,
    ST_DONE,      /* free, and the chosen action was done */
    ST_FAILED,    /* free, but the chosen action failed */
    ST_GONE       /* it no longer exists */
} PopupState;

typedef enum HolderAction
{
    ACT_NONE,
    ACT_EXIT,
    ACT_RESTART,
    ACT_CLOSE_HANDLES
} HolderAction;

typedef struct Holder
{
    AppInfo *app;
    const FindResult *first;  /* in the current search */
    DescribeUse use;
    int handles, total;
    HolderAction action;
    WCHAR why[320];
    HWND primary, more;
    RECT card, why_;
} Holder;

typedef struct Popup
{
    HWND window;
    WCHAR path[MAX_PATH * 4];
    WCHAR name[MAX_PATH];
    BOOL folder;
    BOOL elevated;

    FindSearch *search;   /* what the holders point into */
    FindSearch *pending;  /* a newer search that is still running */
    BOOL again;           /* search again once it ends: its answer is out of date */
    int modal;            /* a confirmation or menu is open, acting on the holders */
    BOOL deferred;        /* the pending search ended while one was open */
    int searches;
    ULONGLONG lastSearch;
    PopupState state;

    Holder holders[MAX_HOLDERS];
    int holderCount;      /* all of them; only MAX_SHOWN get cards */

    int then;
    WCHAR renameTo[MAX_PATH];
    WCHAR moveTo[MAX_PATH * 2];
    WCHAR result[512];    /* what was done, or what went wrong */
    WCHAR newPath[MAX_PATH * 4];

    HANDLE exitProcess;   /* an app being waited for */
    DWORD exitPid;
    WCHAR exitName[128];
    BOOL restarting;

    ULONGLONG started;
    int pulse;
    BOOL notified, trayIcon;

    /* Layout */
    RECT header, thenLabel, footer, bigCheck, message;
    int height;
    HWND thenButtons[THEN_COUNT], showAll, elevate, close, openBin, openLocation, atRestart,
         stopWait;
} Popup;

static const PopupHost *g_host;
static int g_count;

static void Relayout(Popup *p);
static void StartSearch(Popup *p);

void Popup_SetHost(const PopupHost *host)
{
    g_host = host;
}

int Popup_Count(void)
{
    return g_count;
}

static BOOL IsElevated(void)
{
    TOKEN_ELEVATION elevation = { 0 };
    HANDLE token;
    DWORD size;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    {
        if (!GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size))
            elevation.TokenIsElevated = 0;
        CloseHandle(token);
    }
    return elevation.TokenIsElevated != 0;
}

#define S(value) Ui_Scale(p->window, value)

/* ------------------------------------------------------------------------ */
/* Controls                                                                  */
/* ------------------------------------------------------------------------ */

static HWND AddButton(Popup *p, int id, const WCHAR *text, UiVariant variant, DWORD style, int under)
{
    HWND button = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                  0, 0, 0, 0, p->window, (HMENU)(INT_PTR)id,
                                  GetModuleHandleW(NULL), NULL);

    if (!button)
        return NULL;
    SendMessageW(button, WM_SETFONT, (WPARAM)UiFont.semibold, FALSE);
    Ui_SetVariant(button, variant);
    SetPropW(button, PROP_UNDER, (HANDLE)(INT_PTR)under);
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

static void Place(HWND button, int x, int y, int width, int height)
{
    SetWindowPos(button, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ------------------------------------------------------------------------ */
/* Holders                                                                   */
/* ------------------------------------------------------------------------ */

static BOOL IsQuickToLetGo(const AppInfo *app)
{
    static const WCHAR *names[] = { L"SearchIndexer.exe", L"SearchProtocolHost.exe",
                                    L"SearchFilterHost.exe", L"MsMpEng.exe", L"MpDefenderCoreService.exe",
                                    L"OneDrive.exe", L"TiWorker.exe", L"dllhost.exe" };
    int i;

    for (i = 0; i < ARRAYSIZE(names); i++)
    {
        if (_wcsicmp(app->exeName, names[i]) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Whether it can be ended, then whether it can be asked to exit right now. The
 * windows are checked each time, since they change while the pop-up is open. An
 * app already asked to exit has closed its windows, but is still exiting. */
static DWORD ExitState(const Popup *p, const AppInfo *app)
{
    if (app->endError != ERROR_SUCCESS)
        return app->endError;
    if (p->exitProcess && app->pid == p->exitPid)
        return ERROR_SUCCESS;
    return Find_WindowState(app->pid);
}

static void Describe(Popup *p, Holder *h)
{
    const AppInfo *app = h->app;
    DWORD end = ExitState(p, app);

    if (app->shell)
        h->action = app->restartable && !p->elevated ? ACT_RESTART : ACT_NONE;
    else if (end == ERROR_SUCCESS || end == FIND_ERROR_BUSY)
        h->action = ACT_EXIT;
    else if (end == FIND_ERROR_NO_WINDOW && h->handles)
        h->action = ACT_CLOSE_HANDLES;
    else
        h->action = ACT_NONE;

    wcscpy_s(h->why, ARRAYSIZE(h->why), Describe_UseText(h->use, p->folder));

    if (app->shell)
        wcscat_s(h->why, ARRAYSIZE(h->why),
                 L" It may be showing a preview or thumbnail. Closing the preview pane can be enough.");
    else if (IsQuickToLetGo(app))
        wcscat_s(h->why, ARRAYSIZE(h->why), L" It usually lets go within a few seconds.");
    else if (app->service && h->action == ACT_NONE)
        wcscat_s(h->why, ARRAYSIZE(h->why), L" It's a Windows service.");

    if (h->action == ACT_NONE && !app->shell)
    {
        if (app->critical && !p->elevated)
            wcscat_s(h->why, ARRAYSIZE(h->why),
                     L" Windows only lets admins manage this app.");
        else if (app->critical)
            wcscat_s(h->why, ARRAYSIZE(h->why), L" Windows needs it, so it can't be closed here.");
    }
    else if (end == FIND_ERROR_BUSY)
    {
        wcscat_s(h->why, ARRAYSIZE(h->why), L" It has a dialog open. Finish with that first.");
    }
    else if (h->action == ACT_EXIT)
    {
        wcscat_s(h->why, ARRAYSIZE(h->why), L" Exiting asks it to close normally, so it can ask you to save.");
    }
    else if (h->action == ACT_CLOSE_HANDLES)
    {
        wcscat_s(h->why, ARRAYSIZE(h->why),
                 L" It has no window to close. Closing its handle can make it misbehave.");
    }
}

static int __cdecl CompareHolders(const void *a, const void *b)
{
    const Holder *x = a, *y = b;

    if (x->use != y->use)
        return (int)y->use - (int)x->use;
    return _wcsicmp(x->app->name, y->app->name);
}

static void PrimaryText(const Holder *h, WCHAR *text, size_t length)
{
    WCHAR name[40];

    wcsncpy_s(name, ARRAYSIZE(name), h->app->name, _TRUNCATE);
    switch (h->action)
    {
    case ACT_EXIT:
        _snwprintf_s(text, length, _TRUNCATE, L"Exit %s", name);
        break;
    case ACT_RESTART:
        _snwprintf_s(text, length, _TRUNCATE, L"Restart %s", name);
        break;
    case ACT_CLOSE_HANDLES:
        if (h->handles == 1)
            wcsncpy_s(text, length, L"Close its handle", _TRUNCATE);
        else
            _snwprintf_s(text, length, _TRUNCATE, L"Close its %d handles", h->handles);
        break;
    default:
        text[0] = 0;
        break;
    }
}

/* Rebuilds the holders from the current search. The buttons are only made
 * again if something about them changed, so that the focus is kept. */
static void BuildHolders(Popup *p)
{
    Holder found[MAX_HOLDERS];
    AppInfo *apps[MAX_HOLDERS];
    int count = 0, i, j;
    size_t k, total = p->search ? Find_Count(p->search) : 0;
    BOOL same;
    DWORD self = GetCurrentProcessId();

    ZeroMemory(found, sizeof(found));
    for (k = 0; k < total; k++)
    {
        const FindResult *r = Find_Get(p->search, k);
        DescribeUse use;

        if (r->pid == self)
            continue;
        for (i = 0; i < count; i++)
        {
            if (found[i].first->pid == r->pid &&
                found[i].first->processCreateTime == r->processCreateTime)
                break;
        }
        if (i == count)
        {
            if (count == MAX_HOLDERS)
                continue;
            found[count].first = r;
            found[count].app = App_Get(r);
            if (!found[count].app)
                continue;
            count++;
        }
        use = Describe_Use(r, p->folder);
        if (use > found[i].use)
            found[i].use = use;
        found[i].total++;
        if (r->kind == FIND_HANDLE)
            found[i].handles++;
    }

    for (i = 0; i < count; i++)
        apps[i] = found[i].app;
    App_LoadRestart(apps, min(count, MAX_SHOWN * 2));
    for (i = 0; i < count; i++)
        Describe(p, &found[i]);
    qsort(found, (size_t)count, sizeof(*found), CompareHolders);

    same = count == p->holderCount;
    for (i = 0; same && i < count; i++)
    {
        same = found[i].app == p->holders[i].app && found[i].action == p->holders[i].action &&
               found[i].handles == p->holders[i].handles &&
               wcscmp(found[i].why, p->holders[i].why) == 0;
    }

    if (same)
    {
        for (i = 0; i < count; i++)
        {
            p->holders[i].first = found[i].first;
            p->holders[i].total = found[i].total;
            p->holders[i].use = found[i].use;
        }
        return;
    }

    for (i = 0; i < p->holderCount; i++)
    {
        RemoveButton(&p->holders[i].primary);
        RemoveButton(&p->holders[i].more);
    }
    memcpy(p->holders, found, sizeof(found));
    p->holderCount = count;

    for (j = 0; j < min(count, MAX_SHOWN); j++)
    {
        Holder *h = &p->holders[j];
        WCHAR text[96];

        PrimaryText(h, text, ARRAYSIZE(text));
        if (text[0])
            h->primary = AddButton(p, IDC_PRIMARY + j, text, j == 0 ? UI_PRIMARY : UI_SECONDARY,
                                   BS_PUSHBUTTON, UNDER_CARD);
        h->more = AddButton(p, IDC_MORE + j, L"More", UI_MENU, BS_PUSHBUTTON, UNDER_CARD);
    }
}

/* ------------------------------------------------------------------------ */
/* Searching and watching                                                    */
/* ------------------------------------------------------------------------ */

static void StartSearch(Popup *p)
{
    FindOptions options = { 0 };

    if (p->pending)
    {
        p->again = TRUE;
        return;
    }
    options.path = p->path;
    options.folder = p->folder;
    App_Begin();
    p->pending = Find_Start(&options, p->window, WM_POPUP_SEARCHED);
    p->lastSearch = GetTickCount64();
}

static void Notify(Popup *p, const WCHAR *title, const WCHAR *text)
{
    NOTIFYICONDATAW icon = { sizeof(icon) };
    FLASHWINFO flash = { sizeof(flash) };

    if (GetForegroundWindow() == p->window || p->notified)
        return;
    p->notified = TRUE;

    flash.hwnd = p->window;
    flash.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;
    FlashWindowEx(&flash);

    /* A notification needs an icon in the notification area while it shows. */
    icon.hWnd = p->window;
    icon.uID = 1;
    icon.uFlags = NIF_ICON | NIF_TIP | NIF_INFO | NIF_MESSAGE;
    icon.uCallbackMessage = WM_POPUP_TRAY;
    LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &icon.hIcon);
    wcscpy_s(icon.szTip, ARRAYSIZE(icon.szTip), L"What's using this?");
    wcsncpy_s(icon.szInfoTitle, ARRAYSIZE(icon.szInfoTitle), title, _TRUNCATE);
    wcsncpy_s(icon.szInfo, ARRAYSIZE(icon.szInfo), text, _TRUNCATE);
    icon.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    if (Shell_NotifyIconW(NIM_ADD, &icon))
        p->trayIcon = TRUE;
    if (icon.hIcon)
        DestroyIcon(icon.hIcon);
}

static void RemoveTrayIcon(Popup *p)
{
    NOTIFYICONDATAW icon = { sizeof(icon) };

    if (!p->trayIcon)
        return;
    icon.hWnd = p->window;
    icon.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    p->trayIcon = FALSE;
}

static void StopWatching(Popup *p)
{
    KillTimer(p->window, TIMER_TICK);
    KillTimer(p->window, TIMER_PULSE);
}

/* It is free: do what was chosen. */
static void Finish(Popup *p)
{
    HRESULT result = S_OK;
    WCHAR folder[MAX_PATH * 4];

    StopWatching(p);
    p->state = ST_FREE;
    p->result[0] = 0;

    switch (p->then)
    {
    case THEN_RECYCLE:
        result = Files_Recycle(p->window, p->path);
        if (result == S_OK)
            _snwprintf_s(p->result, ARRAYSIZE(p->result), _TRUNCATE,
                         L"%s was moved to the Recycle Bin.", p->name);
        break;
    case THEN_RENAME:
        result = Files_Rename(p->window, p->path, p->renameTo);
        if (result == S_OK)
        {
            wcscpy_s(folder, ARRAYSIZE(folder), p->path);
            *(WCHAR *)Files_Name(folder) = 0;
            _snwprintf_s(p->newPath, ARRAYSIZE(p->newPath), _TRUNCATE, L"%s%s", folder, p->renameTo);
            _snwprintf_s(p->result, ARRAYSIZE(p->result), _TRUNCATE, L"%s was renamed to %s.",
                         p->name, p->renameTo);
        }
        break;
    case THEN_MOVE:
        result = Files_Move(p->window, p->path, p->moveTo);
        if (result == S_OK)
        {
            size_t length = wcslen(p->moveTo);

            _snwprintf_s(p->newPath, ARRAYSIZE(p->newPath), _TRUNCATE, L"%s%s%s", p->moveTo,
                         length && p->moveTo[length - 1] == L'\\' ? L"" : L"\\", p->name);
            _snwprintf_s(p->result, ARRAYSIZE(p->result), _TRUNCATE, L"%s was moved to %s.",
                         p->name, Files_Name(p->moveTo));
        }
        break;
    default:
        break;
    }

    if (p->then == THEN_TELL)
    {
        p->state = ST_FREE;
        Log_Add(L"%s is free", p->path);
        Notify(p, L"It's free", p->name);
    }
    else if (result == S_OK)
    {
        p->state = ST_DONE;
        Log_Add(L"%s", p->result);
        Notify(p, L"Done", p->result);
    }
    else
    {
        p->state = ST_FAILED;
        if (result == S_FALSE)
            _snwprintf_s(p->result, ARRAYSIZE(p->result), _TRUNCATE,
                         L"%s is free, but the change was cancelled.", p->name);
        else
            _snwprintf_s(p->result, ARRAYSIZE(p->result), _TRUNCATE,
                         L"%s is free, but it couldn't be changed (error 0x%08lX).", p->name,
                         (unsigned long)result);
        Log_Add(L"%s", p->result);
        Notify(p, L"It's free", p->result);
    }

    for (int i = 0; i < p->holderCount; i++)
    {
        RemoveButton(&p->holders[i].primary);
        RemoveButton(&p->holders[i].more);
    }
    p->holderCount = 0;
    Relayout(p);
}

static void SearchFinished(Popup *p, const FindSearch *which)
{
    FileState probe;

    /* Only the search still running, once its thread has ended */
    if (!p->pending || which != p->pending || !Find_Wait(p->pending, 500))
        return;

    /* A confirmation or menu is acting on the holders: keep them until it closes. */
    if (p->modal)
    {
        p->deferred = TRUE;
        return;
    }

    /* Something was done while it ran, such as an app exiting: start over. */
    if (p->again)
    {
        p->again = FALSE;
        Find_Free(p->pending);
        p->pending = NULL;
        StartSearch(p);
        return;
    }

    /* The holders point into the old search, so they go first. */
    Find_Free(p->search);
    p->search = p->pending;
    p->pending = NULL;
    p->searches++;

    if (p->state >= ST_FREE)
        return;

    BuildHolders(p);
    probe = Files_Probe(p->path, p->folder);

    if (probe == FS_GONE)
    {
        p->state = ST_GONE;
        StopWatching(p);
        Log_Add(L"%s no longer exists", p->path);
    }
    else if (p->holderCount)
    {
        p->state = ST_IN_USE;
    }
    else if (probe == FS_IN_USE)
    {
        p->state = ST_HIDDEN;
    }
    else if (Find_Error(p->search) == ERROR_SUCCESS)
    {
        Finish(p);
        return;
    }
    Relayout(p);
}

static void Tick(Popup *p)
{
    ULONGLONG now = GetTickCount64(), since = now - p->lastSearch;
    ULONGLONG every = now - p->started < 30000 ? 4000 : 15000;
    RECT clock = p->footer;

    if (p->state != ST_IN_USE && p->state != ST_HIDDEN)
        return;

    /* A free file is confirmed by a search, as a loaded program does not
     * stop the check from succeeding. */
    if (!p->folder)
    {
        FileState probe = Files_Probe(p->path, FALSE);

        if (probe == FS_GONE)
        {
            p->state = ST_GONE;
            StopWatching(p);
            Relayout(p);
            return;
        }
        if (probe == FS_FREE)
            every = 0;
    }
    if (!p->pending && !p->exitProcess && since >= every)
        StartSearch(p);

    InvalidateRect(p->window, &clock, FALSE);
}

/* ------------------------------------------------------------------------ */
/* Actions                                                                   */
/* ------------------------------------------------------------------------ */

static void GetErrorText(DWORD error, WCHAR *text, size_t length)
{
    const WCHAR *known = NULL;

    switch (error)
    {
    case FIND_ERROR_STALE:     known = L"It has changed since the search."; break;
    case FIND_ERROR_BLOCKED:   known = L"Windows needs it, or it can't be checked."; break;
    case FIND_ERROR_SHELL:     known = L"It runs the desktop and taskbar."; break;
    case FIND_ERROR_NO_WINDOW: known = L"It has no window that can be closed safely."; break;
    case FIND_ERROR_BUSY:      known = L"It has a dialog open. Finish with it, then try again."; break;
    case WAIT_TIMEOUT:         known = L"It has not ended yet."; break;
    case ERROR_FAIL_SHUTDOWN:
    case ERROR_FAIL_RESTART:
        known = L"Windows couldn't restart it. It may not support being restarted.";
        break;
    }
    if (known)
        wcsncpy_s(text, length, known, _TRUNCATE);
    else if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
                             error, 0, text, (DWORD)length, NULL))
        _snwprintf_s(text, length, _TRUNCATE, L"Error %lu.", error);
}

/* While a confirmation or menu is open, a search that ends must not replace the
 * holders the caller is acting on: it is handled once the caller has returned. */
static void BeginModal(Popup *p)
{
    p->modal++;
}

static void EndModal(Popup *p)
{
    if (--p->modal == 0 && p->deferred)
    {
        p->deferred = FALSE;
        PostMessageW(p->window, WM_POPUP_SEARCHED, 0, (LPARAM)p->pending);
    }
}

static BOOL Confirm(Popup *p, const WCHAR *text, const WCHAR *yes, BOOL danger)
{
    BOOL ok;

    BeginModal(p);
    ok = Ui_Confirm(p->window, L"What's using this?", text, yes, L"Cancel", danger);
    EndModal(p);
    return ok;
}

static void ShowError(Popup *p, const WCHAR *what, DWORD error)
{
    WCHAR reason[512], message[768];

    GetErrorText(error, reason, ARRAYSIZE(reason));
    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, L"%s\n\n%s", what, reason);
    BeginModal(p);
    Ui_Show(p->window, L"What's using this?", message);
    EndModal(p);
}

static void ExitHolder(Popup *p, Holder *h)
{
    WCHAR message[1024], what[256];
    DWORD error;

    if (p->exitProcess)
        return;
    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                 L"Exit %s?\n\nIt will be asked to close all its windows normally. Save your work "
                 L"if it asks.", h->app->name);
    if (!Confirm(p, message, L"Exit", FALSE))
        return;

    error = Find_RequestExit(h->first, &p->exitProcess);
    if (error != ERROR_SUCCESS)
    {
        _snwprintf_s(what, ARRAYSIZE(what), _TRUNCATE, L"%s was not closed.", h->app->name);
        ShowError(p, what, error);
        return;
    }
    Log_Add(L"Asked %s (%lu) to exit", h->app->name, h->app->pid);
    p->exitPid = h->app->pid;
    wcsncpy_s(p->exitName, ARRAYSIZE(p->exitName), h->app->name, _TRUNCATE);
    SetTimer(p->window, TIMER_EXIT, 250, NULL);
    Relayout(p);
}

static void ForceHolder(Popup *p, Holder *h)
{
    WCHAR message[1024], what[256];
    DWORD error;

    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                 L"Force close %s?\n\nIts unsaved work will be lost, and files it is writing may be "
                 L"damaged.", h->app->name);
    if (!Confirm(p, message, L"Force close", TRUE))
        return;

    error = Find_ForceExit(h->first);
    if (error != ERROR_SUCCESS)
    {
        _snwprintf_s(what, ARRAYSIZE(what), _TRUNCATE, L"%s was not closed.", h->app->name);
        ShowError(p, what, error);
        return;
    }
    Log_Add(L"Force closed %s (%lu)", h->app->name, h->app->pid);
    StartSearch(p);
}

static void CloseHandles(Popup *p, Holder *h)
{
    WCHAR message[1024], what[256];
    size_t k, total = Find_Count(p->search);
    DWORD error, failure = ERROR_SUCCESS;
    int closed = 0;

    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                 L"Close %s in %s?\n\n%s keeps running, but it may crash or lose data when it next "
                 L"uses %s.",
                 h->handles == 1 ? L"its handle" : L"its handles", h->app->name, h->app->name,
                 p->folder ? L"them" : L"the file");
    if (!Confirm(p, message, h->handles == 1 ? L"Close handle" : L"Close handles", h->app->critical))
        return;

    for (k = 0; k < total; k++)
    {
        const FindResult *r = Find_Get(p->search, k);

        if (r->pid != h->first->pid || r->processCreateTime != h->first->processCreateTime ||
            r->kind != FIND_HANDLE)
            continue;
        error = Find_CloseHandle(r);
        if (error == ERROR_SUCCESS)
            closed++;
        else
            failure = error;
    }

    if (closed)
        Log_Add(L"Closed %d handle%s in %s (%lu)", closed, closed == 1 ? L"" : L"s", h->app->name,
                h->app->pid);
    if (failure != ERROR_SUCCESS)
    {
        _snwprintf_s(what, ARRAYSIZE(what), _TRUNCATE, L"%d of %d handles were closed.", closed,
                     h->handles);
        ShowError(p, what, failure);
    }
    StartSearch(p);
}

typedef struct RestartJob
{
    HWND window;
    DWORD pid;
    ULONGLONG createTime;
} RestartJob;

static DWORD WINAPI RestartThread(void *parameter)
{
    RestartJob *job = parameter;
    DWORD error = App_Restart(job->pid, job->createTime);

    PostMessageW(job->window, WM_POPUP_RESTARTED, error, 0);
    free(job);
    return 0;
}

static void RestartHolder(Popup *p, Holder *h)
{
    WCHAR message[1024];
    RestartJob *job;
    HANDLE thread;

    if (p->restarting)
        return;
    _snwprintf_s(message, ARRAYSIZE(message), _TRUNCATE,
                 L"Restart %s?\n\nWindows will ask it to close, then start it again. Apps that "
                 L"support this usually reopen what you had open.", h->app->name);
    if (!Confirm(p, message, L"Restart", FALSE))
        return;

    if ((job = malloc(sizeof(*job))) == NULL)
        return;
    job->window = p->window;
    job->pid = h->app->pid;
    job->createTime = h->app->createTime;
    wcsncpy_s(p->exitName, ARRAYSIZE(p->exitName), h->app->name, _TRUNCATE);

    thread = CreateThread(NULL, 0, RestartThread, job, 0, NULL);
    if (!thread)
    {
        free(job);
        return;
    }
    CloseHandle(thread);
    p->restarting = TRUE;
    Log_Add(L"Restarting %s (%lu)", h->app->name, h->app->pid);
    Relayout(p);
}

static void CopyText(HWND owner, const WCHAR *text)
{
    size_t length = wcslen(text);
    HGLOBAL memory;

    if (!OpenClipboard(owner))
        return;
    EmptyClipboard();
    if ((memory = GlobalAlloc(GMEM_MOVEABLE, (length + 1) * sizeof(WCHAR))) != NULL)
    {
        WCHAR *target = GlobalLock(memory);

        if (target)
        {
            memcpy(target, text, (length + 1) * sizeof(WCHAR));
            GlobalUnlock(memory);
        }
        if (!target || !SetClipboardData(CF_UNICODETEXT, memory))
            GlobalFree(memory);
    }
    CloseClipboard();
}

static void ShowMore(Popup *p, int index)
{
    Holder *h = &p->holders[index];
    const AppInfo *app = h->app;
    DWORD end = ExitState(p, app);
    BOOL canRestart = app->restartable && !p->elevated && (end == ERROR_SUCCESS || app->shell);
    BOOL canExit = end == ERROR_SUCCESS || end == FIND_ERROR_BUSY;
    BOOL canForce = end == ERROR_SUCCESS || end == FIND_ERROR_NO_WINDOW || end == FIND_ERROR_BUSY;
    HMENU menu = Ui_MenuCreate();
    RECT rect;
    WCHAR text[160], details[1024];
    UINT command;

    if (!menu)
        return;
    GetWindowRect(h->more, &rect);

    if (h->action != ACT_RESTART)
        Ui_MenuAdd(menu, CMD_RESTART, L"&Restart", canRestart ? 0 : UI_MENU_DISABLED);
    if (h->action != ACT_EXIT)
        Ui_MenuAdd(menu, CMD_EXIT, L"E&xit app", canExit ? 0 : UI_MENU_DISABLED);
    if (h->action != ACT_CLOSE_HANDLES)
    {
        if (h->handles)
            _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"C&lose %s",
                         h->handles == 1 ? L"its handle" : L"its handles");
        else
            wcscpy_s(text, ARRAYSIZE(text), L"C&lose handle (DLLs and mapped files have none)");
        Ui_MenuAdd(menu, CMD_CLOSE_HANDLES, text,
                   h->handles && !(app->critical && !p->elevated) ? 0 : UI_MENU_DISABLED);
    }
    Ui_MenuAdd(menu, CMD_FORCE, L"&Force close app", canForce ? UI_MENU_DANGER : UI_MENU_DISABLED);
    Ui_MenuAdd(menu, 0, NULL, 0);
    Ui_MenuAdd(menu, CMD_COPY, L"&Copy details", 0);

    /* The holders stay put until the menu and anything it opens have closed. */
    BeginModal(p);
    command = Ui_MenuShow(menu, p->window, rect.left, rect.bottom + 2);

    switch (command)
    {
    case CMD_RESTART:       RestartHolder(p, h); break;
    case CMD_EXIT:          ExitHolder(p, h); break;
    case CMD_CLOSE_HANDLES: CloseHandles(p, h); break;
    case CMD_FORCE:         ForceHolder(p, h); break;
    case CMD_COPY:
        _snwprintf_s(details, ARRAYSIZE(details), _TRUNCATE,
                     L"%s\r\n%s, PID %lu\r\n%s\r\n%s\r\n%s", p->path, app->name, app->pid,
                     app->path[0] ? app->path : app->exeName, h->why,
                     app->company[0] ? app->company : L"");
        CopyText(p->window, details);
        break;
    }
    EndModal(p);
}

static void RunElevated(Popup *p)
{
    WCHAR program[MAX_PATH * 4];
    ShellArgs args = { SHELL_OPEN };
    WCHAR *parameters;
    DWORD length = GetModuleFileNameW(NULL, program, ARRAYSIZE(program));

    if (!length || length >= ARRAYSIZE(program))
        return;
    args.text = p->path;
    args.exact = TRUE;
    args.folder = p->folder;
    parameters = Shell_FormatArgs(&args);
    if (parameters &&
        (INT_PTR)ShellExecuteW(p->window, L"runas", program, parameters, NULL, SW_SHOWNORMAL) > 32)
        DestroyWindow(p->window);
    free(parameters);
}

static void ChooseThen(Popup *p, int choice)
{
    WCHAR text[MAX_PATH + 32], value[MAX_PATH];
    int previous = p->then;
    BOOL ok = TRUE;

    if (choice == THEN_RENAME)
    {
        wcscpy_s(value, ARRAYSIZE(value), p->renameTo[0] ? p->renameTo : p->name);
        ok = Ui_Ask(p->window, L"What's using this?",
                    L"Rename it to\n\nIt's renamed as soon as nothing is using it.", L"Rename",
                    value, ARRAYSIZE(value)) &&
             !wcspbrk(value, L"\\/:*?\"<>|");
        if (ok)
            wcscpy_s(p->renameTo, ARRAYSIZE(p->renameTo), value);
    }
    else if (choice == THEN_MOVE)
    {
        ok = Files_PickFolder(p->window, p->moveTo, ARRAYSIZE(p->moveTo));
    }

    if (!ok)
        choice = previous;
    p->then = choice;

    for (int i = 0; i < THEN_COUNT; i++)
        Button_SetCheck(p->thenButtons[i], i == choice ? BST_CHECKED : BST_UNCHECKED);

    if (p->renameTo[0])
    {
        _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"Rename to %s", p->renameTo);
        SetWindowTextW(p->thenButtons[THEN_RENAME], text);
    }
    if (p->moveTo[0])
    {
        _snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"Move to %s", Files_Name(p->moveTo));
        SetWindowTextW(p->thenButtons[THEN_MOVE], text);
    }
    Relayout(p);
}

static void OpenLocation(const WCHAR *path)
{
    PIDLIST_ABSOLUTE item;

    if (SUCCEEDED(SHParseDisplayName(path, NULL, &item, 0, NULL)))
    {
        SHOpenFolderAndSelectItems(item, 0, NULL, 0);
        ILFree(item);
    }
}

/* ------------------------------------------------------------------------ */
/* Layout and drawing                                                        */
/* ------------------------------------------------------------------------ */

static int TextHeight(Popup *p, const WCHAR *text, HFONT font, int width)
{
    RECT rect = { 0, 0, width, 0 };
    HDC dc = GetDC(p->window);
    HGDIOBJ old = SelectObject(dc, font);

    DrawTextW(dc, text, -1, &rect, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(p->window, dc);
    return rect.bottom;
}

static BOOL Watching(const Popup *p)
{
    return p->state == ST_CHECKING || p->state == ST_IN_USE || p->state == ST_HIDDEN;
}

static void Relayout(Popup *p)
{
    MONITORINFO monitor = { sizeof(monitor) };
    RECT window, frame;
    int width = S(POPUP_WIDTH), inner = width - 2 * S(PAD);
    int y = S(PAD), x, i, height, shown = min(p->holderCount, MAX_SHOWN);
    BOOL watching = Watching(p);

    /* Header */
    SetRect(&p->header, S(PAD), y, width - S(PAD), y + S(52));
    y = p->header.bottom + S(12);

    SetRectEmpty(&p->bigCheck);
    SetRectEmpty(&p->message);

    if (p->state == ST_FREE || p->state == ST_DONE || p->state == ST_FAILED || p->state == ST_GONE)
    {
        height = TextHeight(p, p->result[0] ? p->result : L"X", UiFont.normal, inner);
        SetRect(&p->message, S(PAD), y, width - S(PAD), y + height);
        y += height + S(16);
    }
    else if (p->state == ST_HIDDEN)
    {
        height = TextHeight(p, L"X\nX\nX", UiFont.normal, inner - 2 * S(CARD_PAD));
        SetRect(&p->message, S(PAD), y, width - S(PAD), y + height + 2 * S(CARD_PAD));
        y = p->message.bottom + S(12);
    }

    /* Cards */
    for (i = 0; i < shown && watching; i++)
    {
        Holder *h = &p->holders[i];
        int top = y, why = TextHeight(p, h->why, UiFont.normal, inner - 2 * S(CARD_PAD));

        y += S(CARD_PAD);
        y += S(36) + S(8); /* icon, name and details */
        SetRect(&h->why_, S(PAD) + S(CARD_PAD), y, width - S(PAD) - S(CARD_PAD), y + why);
        y += why + S(12);

        x = S(PAD) + S(CARD_PAD);
        if (h->primary)
        {
            int w = Ui_ButtonWidth(h->primary);
            Place(h->primary, x, y, w, S(BUTTON_HEIGHT));
            EnableWindow(h->primary, !p->exitProcess && !p->restarting);
            x += w + S(8);
        }
        if (h->more)
        {
            Place(h->more, x, y, Ui_ButtonWidth(h->more), S(BUTTON_HEIGHT));
            EnableWindow(h->more, !p->exitProcess && !p->restarting);
        }
        y += S(BUTTON_HEIGHT) + S(CARD_PAD);
        SetRect(&h->card, S(PAD), top, width - S(PAD), y);
        y += S(10);
    }
    for (; i < p->holderCount && i < MAX_HOLDERS; i++)
        SetRectEmpty(&p->holders[i].card);
    if (p->holderCount > shown && watching)
        y += S(22); /* "and N more apps" */

    /* Waiting for an app to exit */
    if (p->stopWait && !p->exitProcess)
        RemoveButton(&p->stopWait);
    if (p->exitProcess && !p->stopWait)
        p->stopWait = AddButton(p, IDC_POPUP_STOPWAIT, L"Stop waiting", UI_SECONDARY, BS_PUSHBUTTON,
                                UNDER_PAGE);
    if (p->exitProcess || p->restarting)
    {
        y += S(4);
        if (p->stopWait)
            Place(p->stopWait, width - S(PAD) - Ui_ButtonWidth(p->stopWait), y,
                  Ui_ButtonWidth(p->stopWait), S(BUTTON_HEIGHT));
        y += S(BUTTON_HEIGHT) + S(12);
    }

    /* When it's free */
    SetRectEmpty(&p->thenLabel);
    for (i = 0; i < THEN_COUNT; i++)
        ShowWindow(p->thenButtons[i], watching ? SW_SHOWNA : SW_HIDE);
    if (watching)
    {
        SetRect(&p->thenLabel, S(PAD), y, width - S(PAD), y + S(20));
        y += S(26);
        x = S(PAD);
        for (i = 0; i < THEN_COUNT; i++)
        {
            int w = min(Ui_ButtonWidth(p->thenButtons[i]), inner);

            if (x + w > width - S(PAD))
            {
                x = S(PAD);
                y += S(CHIP_HEIGHT) + S(8);
            }
            Place(p->thenButtons[i], x, y, w, S(CHIP_HEIGHT));
            x += w + S(8);
        }
        y += S(CHIP_HEIGHT) + S(20);
    }

    /* After it's free */
    RemoveButton(&p->openBin);
    RemoveButton(&p->openLocation);
    if (p->state == ST_DONE && p->then == THEN_RECYCLE)
        p->openBin = AddButton(p, IDC_OPENBIN, L"Open Recycle Bin", UI_SECONDARY, BS_PUSHBUTTON,
                               UNDER_PAGE);
    if (p->state == ST_DONE && (p->then == THEN_RENAME || p->then == THEN_MOVE))
        p->openLocation = AddButton(p, IDC_OPENLOCATION, L"Show in folder", UI_SECONDARY,
                                    BS_PUSHBUTTON, UNDER_PAGE);
    if (p->state == ST_FREE && p->then == THEN_TELL)
        p->openLocation = AddButton(p, IDC_OPENLOCATION, L"Show in folder", UI_SECONDARY,
                                    BS_PUSHBUTTON, UNDER_PAGE);

    /* Footer */
    SetRect(&p->footer, 0, y, width, y + S(60));
    x = width - S(PAD);
    {
        int middle = y + (S(60) - S(BUTTON_HEIGHT)) / 2;
        int w;

        w = Ui_ButtonWidth(p->close);
        x -= w;
        Place(p->close, x, middle, w, S(BUTTON_HEIGHT));
        SetWindowTextW(p->close, watching ? L"Close" : L"Done");
        Ui_SetVariant(p->close, watching ? UI_SECONDARY : UI_PRIMARY);
        x -= S(8);

        ShowWindow(p->showAll, p->state != ST_GONE ? SW_SHOWNA : SW_HIDE);
        if (p->state != ST_GONE)
        {
            w = Ui_ButtonWidth(p->showAll);
            x -= w;
            Place(p->showAll, x, middle, w, S(BUTTON_HEIGHT));
            x -= S(8);
        }

        if (p->openBin || p->openLocation)
        {
            HWND extra = p->openBin ? p->openBin : p->openLocation;

            w = Ui_ButtonWidth(extra);
            Place(extra, S(PAD), middle, w, S(BUTTON_HEIGHT));
            SetPropW(extra, PROP_UNDER, (HANDLE)UNDER_FOOTER);
        }

        RemoveButton(&p->elevate);
        RemoveButton(&p->atRestart);
        if (watching && p->state != ST_CHECKING && !p->elevated)
        {
            p->elevate = AddButton(p, IDC_POPUP_ELEVATE, L"Run as admin",
                                   p->state == ST_HIDDEN ? UI_SHIELD : UI_SHIELD, BS_PUSHBUTTON,
                                   UNDER_FOOTER);
            Button_SetElevationRequiredState(p->elevate, TRUE);
            w = Ui_ButtonWidth(p->elevate);
            Place(p->elevate, S(PAD), middle, w, S(BUTTON_HEIGHT));
        }
        else if (watching && p->state != ST_CHECKING && p->elevated && !p->folder)
        {
            p->atRestart = AddButton(p, IDC_ATRESTART, L"Delete at restart", UI_GHOST,
                                     BS_PUSHBUTTON, UNDER_FOOTER);
            w = Ui_ButtonWidth(p->atRestart);
            Place(p->atRestart, S(PAD), middle, w, S(BUTTON_HEIGHT));
        }
    }
    y = p->footer.bottom;
    p->height = y;

    /* Resize, keeping the top left corner, but on the screen */
    frame.left = frame.top = 0;
    frame.right = width;
    frame.bottom = y;
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(p->window, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(p->window, GWL_EXSTYLE),
                             GetDpiForWindow(p->window));
    GetWindowRect(p->window, &window);
    GetMonitorInfoW(MonitorFromWindow(p->window, MONITOR_DEFAULTTONEAREST), &monitor);
    x = window.left;
    i = window.top;
    height = frame.bottom - frame.top;
    if (i + height > monitor.rcWork.bottom)
        i = max(monitor.rcWork.top, monitor.rcWork.bottom - height);
    SetWindowPos(p->window, NULL, x, i, frame.right - frame.left, height,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    /* Animation only while there is something to wait for */
    if (watching && Ui_Animations())
        SetTimer(p->window, TIMER_PULSE, 40, NULL);
    else
        KillTimer(p->window, TIMER_PULSE);

    InvalidateRect(p->window, NULL, FALSE);
}

static void DrawHeader(Popup *p, HDC dc)
{
    WCHAR title[MAX_PATH + 64], subtitle[MAX_PATH * 4 + 64], folder[MAX_PATH * 4];
    RECT rect = p->header;
    int size = S(40);
    RECT badge = { rect.left, rect.top + S(4), rect.left + size, rect.top + S(4) + size };
    COLORREF tint = Ui.accent;
    const WCHAR *glyph = UI_GLYPH_LOCK;

    switch (p->state)
    {
    case ST_CHECKING:
        _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"Checking %s", p->name);
        tint = Ui.textSecondary;
        glyph = UI_GLYPH_SEARCH;
        break;
    case ST_IN_USE:
        _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"%s is in use", p->name);
        break;
    case ST_HIDDEN:
        _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"%s is in use", p->name);
        break;
    case ST_FREE:
        _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"%s is free", p->name);
        tint = Ui.green;
        glyph = UI_GLYPH_CHECK;
        break;
    case ST_DONE:
        wcscpy_s(title, ARRAYSIZE(title), L"Done");
        tint = Ui.green;
        glyph = UI_GLYPH_CHECK;
        break;
    case ST_FAILED:
        _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"%s is free", p->name);
        tint = Ui.green;
        glyph = UI_GLYPH_CHECK;
        break;
    case ST_GONE:
        _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"%s no longer exists", p->name);
        tint = Ui.textSecondary;
        glyph = UI_GLYPH_INFO;
        break;
    }

    Ui_RoundRect(dc, &badge, S(UI_RADIUS_MEDIUM), Ui.highContrast ? Ui.background
                                                                   : Ui_Blend(tint, Ui.background, 16),
                 Ui.highContrast ? Ui.text : CLR_NONE);
    Ui_Glyph(dc, glyph, badge, Ui.highContrast ? Ui.text : tint);

    rect.left = badge.right + S(14);
    rect.bottom = rect.top + S(28);
    Ui_Text(dc, title, rect, UiFont.title, Ui.text,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    wcscpy_s(folder, ARRAYSIZE(folder), p->path);
    *(WCHAR *)Files_Name(folder) = 0;
    if (p->state == ST_IN_USE)
        _snwprintf_s(subtitle, ARRAYSIZE(subtitle), _TRUNCATE, L"Used by %d app%s \x00B7 %s",
                     p->holderCount, p->holderCount == 1 ? L"" : L"s", folder);
    else
        wcsncpy_s(subtitle, ARRAYSIZE(subtitle), folder, _TRUNCATE);
    rect.top = rect.bottom;
    rect.bottom = rect.top + S(22);
    Ui_Text(dc, subtitle, rect, UiFont.caption, Ui.textSecondary,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_PATH_ELLIPSIS);

    /* A moving bar while the first search runs */
    if (p->state == ST_CHECKING)
    {
        RECT track = { p->header.left, p->header.bottom + S(4), p->header.right,
                       p->header.bottom + S(6) };
        RECT bar = track;
        int span = (track.right - track.left) / 3;

        SetDCBrushColor(dc, Ui.border);
        FillRect(dc, &track, GetStockObject(DC_BRUSH));
        if (Ui_Animations())
        {
            bar.left = track.left - span + ((track.right - track.left + span) * p->pulse) / 100;
            bar.right = bar.left + span;
            bar.left = max(bar.left, track.left);
            bar.right = min(bar.right, track.right);
        }
        if (bar.right > bar.left)
        {
            SetDCBrushColor(dc, Ui.accent);
            FillRect(dc, &bar, GetStockObject(DC_BRUSH));
        }
    }
}

static void DrawCard(Popup *p, HDC dc, const Holder *h)
{
    RECT rect = h->card, line;
    WCHAR detail[256], since[64];
    int icon = S(32);
    HICON image;

    Ui_RoundRect(dc, &rect, S(UI_RADIUS_MEDIUM), Ui.card, Ui.border);

    image = App_Icon(h->app, icon);
    if (image)
        DrawIconEx(dc, rect.left + S(CARD_PAD), rect.top + S(CARD_PAD) + S(2), image, icon, icon, 0,
                   NULL, DI_NORMAL);

    line.left = rect.left + S(CARD_PAD) + icon + S(12);
    line.right = rect.right - S(CARD_PAD);
    line.top = rect.top + S(CARD_PAD);
    line.bottom = line.top + S(20);
    Ui_Text(dc, h->app->name, line, UiFont.semibold, Ui.text,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    Describe_Time(h->app->createTime, since, ARRAYSIZE(since));
    if (h->app->service)
        _snwprintf_s(detail, ARRAYSIZE(detail), _TRUNCATE, L"%s \x00B7 service \x00B7 PID %lu",
                     h->app->exeName, h->app->pid);
    else if (since[0])
        _snwprintf_s(detail, ARRAYSIZE(detail), _TRUNCATE, L"%s \x00B7 PID %lu \x00B7 since %s",
                     h->app->exeName, h->app->pid, since);
    else
        _snwprintf_s(detail, ARRAYSIZE(detail), _TRUNCATE, L"%s \x00B7 PID %lu", h->app->exeName,
                     h->app->pid);
    line.top = line.bottom;
    line.bottom = line.top + S(18);
    Ui_Text(dc, detail, line, UiFont.caption, Ui.textTertiary,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    Ui_Text(dc, h->why, h->why_, UiFont.normal, Ui.textSecondary, DT_WORDBREAK | DT_NOPREFIX);
}

static void DrawFooter(Popup *p, HDC dc)
{
    RECT rect = p->footer, text, dot;
    WCHAR status[160];
    ULONGLONG seconds = (GetTickCount64() - p->started) / 1000;
    int size = S(8);

    SetDCBrushColor(dc, Ui.secondary);
    FillRect(dc, &rect, GetStockObject(DC_BRUSH));
    rect.bottom = rect.top + 1;
    SetDCBrushColor(dc, Ui.border);
    FillRect(dc, &rect, GetStockObject(DC_BRUSH));

    /* Only when nothing else is on the left */
    if (p->elevate || p->atRestart || p->openBin || p->openLocation)
        return;

    status[0] = 0;
    if (p->state == ST_CHECKING)
        wcscpy_s(status, ARRAYSIZE(status), L"Searching every app...");
    else if (Watching(p))
        _snwprintf_s(status, ARRAYSIZE(status), _TRUNCATE, L"Watching \x00B7 %llu:%02llu",
                     seconds / 60, seconds % 60);
    if (!status[0])
        return;

    dot.left = S(PAD);
    dot.top = (p->footer.top + p->footer.bottom - size) / 2;
    dot.right = dot.left + size;
    dot.bottom = dot.top + size;
    if (Ui_Animations() && Watching(p))
    {
        RECT ring = dot;
        int grow = (S(6) * p->pulse) / 100;

        InflateRect(&ring, grow, grow);
        Ui_RoundRect(dc, &ring, (ring.bottom - ring.top) / 2, CLR_NONE,
                     Ui_Blend(Ui.green, Ui.secondary, 100 - p->pulse));
    }
    Ui_RoundRect(dc, &dot, size / 2, Ui.green, CLR_NONE);

    text = p->footer;
    text.left = dot.right + S(10);
    text.right = p->footer.right / 2;
    Ui_Text(dc, status, text, UiFont.caption, Ui.textSecondary,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

static void Paint(Popup *p)
{
    PAINTSTRUCT paint;
    HDC screen = BeginPaint(p->window, &paint), dc;
    HBITMAP bitmap;
    HGDIOBJ old;
    RECT client;
    int i;

    GetClientRect(p->window, &client);
    dc = CreateCompatibleDC(screen);
    bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
    old = SelectObject(dc, bitmap);

    SetDCBrushColor(dc, Ui.background);
    FillRect(dc, &client, GetStockObject(DC_BRUSH));

    DrawHeader(p, dc);

    if (!IsRectEmpty(&p->message))
    {
        if (p->state == ST_HIDDEN)
        {
            RECT inner = p->message;

            Ui_RoundRect(dc, &p->message, S(UI_RADIUS_MEDIUM), Ui.card, Ui.border);
            InflateRect(&inner, -S(CARD_PAD), -S(CARD_PAD));
            Ui_Text(dc, p->elevated
                        ? L"Something is using it, but Windows won't say what. It may be a "
                          L"protected app, or one that doesn't respond."
                        : L"Something Windows hides from normal apps is using it, such as a "
                          L"service or another user's app. Run as admin to see what.",
                    inner, UiFont.normal, Ui.textSecondary, DT_WORDBREAK | DT_NOPREFIX);
        }
        else
        {
            const WCHAR *text = p->result[0] ? p->result :
                                p->state == ST_GONE ? L"It may have been deleted, moved or renamed." :
                                p->folder ? L"Nothing is using it or anything in it now."
                                          : L"Nothing is using it now. You can change or delete it.";
            Ui_Text(dc, text, p->message, UiFont.normal, Ui.textSecondary, DT_WORDBREAK | DT_NOPREFIX);
        }
    }

    if (Watching(p))
    {
        for (i = 0; i < min(p->holderCount, MAX_SHOWN); i++)
            DrawCard(p, dc, &p->holders[i]);

        if (p->holderCount > MAX_SHOWN)
        {
            WCHAR more[96];
            RECT rect = p->holders[MAX_SHOWN - 1].card;

            rect.top = rect.bottom + S(6);
            rect.bottom = rect.top + S(20);
            _snwprintf_s(more, ARRAYSIZE(more), _TRUNCATE,
                         L"And %d more app%s. Show all handles to see them.",
                         p->holderCount - MAX_SHOWN, p->holderCount - MAX_SHOWN == 1 ? L"" : L"s");
            Ui_Text(dc, more, rect, UiFont.caption, Ui.textSecondary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }

        if (p->exitProcess || p->restarting)
        {
            WCHAR waiting[256];
            RECT rect = p->footer;

            _snwprintf_s(waiting, ARRAYSIZE(waiting), _TRUNCATE,
                         p->restarting ? L"Restarting %s..."
                                       : L"Waiting for %s to exit. Check it for a save prompt.",
                         p->exitName);
            rect.left = S(PAD);
            rect.right = p->stopWait ? rect.right - S(PAD) - Ui_ButtonWidth(p->stopWait) - S(8)
                                     : rect.right - S(PAD);
            rect.bottom = p->thenLabel.top - S(12);
            rect.top = rect.bottom - S(BUTTON_HEIGHT);
            Ui_Text(dc, waiting, rect, UiFont.normal, Ui.accent,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }

        if (!IsRectEmpty(&p->thenLabel))
            Ui_Text(dc, L"WHEN IT'S FREE", p->thenLabel, UiFont.captionBold, Ui.textTertiary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }

    DrawFooter(p, dc);

    BitBlt(screen, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(p->window, &paint);
}

/* ------------------------------------------------------------------------ */
/* Window                                                                    */
/* ------------------------------------------------------------------------ */

static void Create(Popup *p)
{
    static const WCHAR *choices[THEN_COUNT] = { L"Just tell me", L"Move to Recycle Bin",
                                                L"Rename...", L"Move..." };
    HICON icon;
    int i;

    p->elevated = IsElevated();
    p->started = GetTickCount64();
    Ui_ThemeTitleBar(p->window, Ui.background);

    if (SUCCEEDED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &icon)))
        SendMessageW(p->window, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    if (SUCCEEDED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), LIM_LARGE, &icon)))
        SendMessageW(p->window, WM_SETICON, ICON_BIG, (LPARAM)icon);

    for (i = 0; i < THEN_COUNT; i++)
    {
        p->thenButtons[i] = AddButton(p, IDC_THEN + i, choices[i], UI_CHIP,
                                      BS_AUTORADIOBUTTON | (i == 0 ? WS_GROUP : 0), UNDER_PAGE);
        SendMessageW(p->thenButtons[i], WM_SETFONT, (WPARAM)UiFont.normal, FALSE);
    }
    Button_SetCheck(p->thenButtons[0], BST_CHECKED);
    p->showAll = AddButton(p, IDC_SHOWALL, L"Show all handles", UI_LINK, BS_PUSHBUTTON | WS_GROUP,
                           UNDER_FOOTER);
    p->close = AddButton(p, IDC_POPUP_CLOSE, L"Close", UI_SECONDARY, BS_PUSHBUTTON, UNDER_FOOTER);

    p->state = ST_CHECKING;
    Relayout(p);
    StartSearch(p);
    SetTimer(p->window, TIMER_TICK, 1000, NULL);
}

static void Destroy(Popup *p)
{
    StopWatching(p);
    KillTimer(p->window, TIMER_EXIT);
    RemoveTrayIcon(p);
    Find_Free(p->pending);
    Find_Free(p->search);
    if (p->exitProcess)
        CloseHandle(p->exitProcess);
    for (int i = 0; i < p->holderCount; i++)
    {
        RemoveButton(&p->holders[i].primary);
        RemoveButton(&p->holders[i].more);
    }
    free(p);
}

static void FocusFirst(Popup *p)
{
    if (p->holderCount && p->holders[0].primary)
        SetFocus(p->holders[0].primary);
    else if (p->holderCount && p->holders[0].more)
        SetFocus(p->holders[0].more);
    else
        SetFocus(p->close);
}

static LRESULT CALLBACK PopupProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    Popup *p = (Popup *)GetWindowLongPtrW(window, GWLP_USERDATA);
    LRESULT result;

    if (p && Ui_MenuMessage(window, message, wParam, lParam, &result))
        return result;

    switch (message)
    {
    case WM_NCCREATE:
        p = ((CREATESTRUCTW *)lParam)->lpCreateParams;
        p->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)p);
        break;

    case WM_CREATE:
        Create(p);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        Paint(p);
        return 0;

    case WM_CTLCOLORBTN:
        {
            INT_PTR under = (INT_PTR)GetPropW((HWND)lParam, PROP_UNDER);

            return Ui_ControlColor((HDC)wParam, Ui.text,
                                   under == UNDER_CARD ? Ui.card :
                                   under == UNDER_FOOTER ? Ui.secondary : Ui.background);
        }

    case WM_NOTIFY:
        if (((const NMHDR *)lParam)->code == NM_CUSTOMDRAW)
            return Ui_DrawButton((const NMCUSTOMDRAW *)lParam);
        break;

    case WM_TIMER:
        if (wParam == TIMER_TICK)
        {
            Tick(p);
        }
        else if (wParam == TIMER_PULSE)
        {
            RECT rect = p->footer;

            p->pulse = (p->pulse + 3) % 100;
            InvalidateRect(window, &rect, FALSE);
            if (p->state == ST_CHECKING)
            {
                rect = p->header;
                rect.bottom += S(8);
                InvalidateRect(window, &rect, FALSE);
            }
        }
        else if (wParam == TIMER_EXIT && p->exitProcess &&
                 WaitForSingleObject(p->exitProcess, 0) == WAIT_OBJECT_0)
        {
            KillTimer(window, TIMER_EXIT);
            CloseHandle(p->exitProcess);
            p->exitProcess = NULL;
            Log_Add(L"%s exited", p->exitName);
            Relayout(p);
            StartSearch(p);
        }
        return 0;

    case WM_POPUP_SEARCHED:
        SearchFinished(p, (const FindSearch *)lParam);
        if (p->state == ST_IN_USE && p->searches == 1)
            FocusFirst(p);
        return 0;

    case WM_POPUP_RESTARTED:
        p->restarting = FALSE;
        if (wParam != ERROR_SUCCESS)
        {
            WCHAR what[256];

            Log_Add(L"Restarting %s failed (error %lu)", p->exitName, (DWORD)wParam);
            _snwprintf_s(what, ARRAYSIZE(what), _TRUNCATE, L"%s was not restarted.", p->exitName);
            ShowError(p, what, (DWORD)wParam);
        }
        else
        {
            Log_Add(L"Restarted %s", p->exitName);
        }
        Relayout(p);
        StartSearch(p);
        return 0;

    case WM_POPUP_TRAY:
        if (LOWORD(lParam) == NIN_BALLOONUSERCLICK || LOWORD(lParam) == WM_LBUTTONUP)
        {
            ShowWindow(window, SW_RESTORE);
            SetForegroundWindow(window);
        }
        if (LOWORD(lParam) == NIN_BALLOONTIMEOUT || LOWORD(lParam) == NIN_BALLOONUSERCLICK)
            RemoveTrayIcon(p);
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE)
            p->notified = p->state >= ST_FREE; /* seen */
        break;

    case WM_COMMAND:
        {
            int id = LOWORD(wParam);

            if (id >= IDC_PRIMARY && id < IDC_PRIMARY + MAX_SHOWN && id - IDC_PRIMARY < p->holderCount)
            {
                Holder *h = &p->holders[id - IDC_PRIMARY];

                switch (h->action)
                {
                case ACT_EXIT:          ExitHolder(p, h); break;
                case ACT_RESTART:       RestartHolder(p, h); break;
                case ACT_CLOSE_HANDLES: CloseHandles(p, h); break;
                default: break;
                }
            }
            else if (id >= IDC_MORE && id < IDC_MORE + MAX_SHOWN && id - IDC_MORE < p->holderCount)
            {
                ShowMore(p, id - IDC_MORE);
            }
            else if (id >= IDC_THEN && id < IDC_THEN + THEN_COUNT && HIWORD(wParam) == BN_CLICKED)
            {
                /* Arrow keys also check a choice: only ask when it is clicked. */
                int choice = id - IDC_THEN;
                if (choice != p->then || choice == THEN_RENAME || choice == THEN_MOVE)
                    ChooseThen(p, choice);
            }
            else
            {
                switch (id)
                {
                case IDC_SHOWALL:
                    if (g_host && g_host->showAll)
                        g_host->showAll(p->path, p->folder);
                    DestroyWindow(window);
                    break;
                case IDC_POPUP_ELEVATE:
                    RunElevated(p);
                    break;
                case IDC_POPUP_CLOSE:
                case IDCANCEL:
                    DestroyWindow(window);
                    break;
                case IDC_OPENBIN:
                    Files_OpenRecycleBin();
                    break;
                case IDC_OPENLOCATION:
                    OpenLocation(p->newPath[0] ? p->newPath : p->path);
                    break;
                case IDC_POPUP_STOPWAIT:
                    if (p->exitProcess)
                    {
                        KillTimer(window, TIMER_EXIT);
                        CloseHandle(p->exitProcess);
                        p->exitProcess = NULL;
                        Relayout(p);
                    }
                    break;
                case IDC_ATRESTART:
                    if (Ui_Confirm(window, L"What's using this?",
                                   L"Delete it when Windows next restarts?\n\nIt is deleted "
                                   L"permanently, without going to the Recycle Bin, before apps "
                                   L"start.", L"Delete at restart", L"Cancel", TRUE))
                    {
                        DWORD error = Files_DeleteOnRestart(p->path);

                        if (error == ERROR_SUCCESS)
                        {
                            Log_Add(L"%s will be deleted when Windows restarts", p->path);
                            Ui_Show(window, L"What's using this?",
                                    L"It will be deleted when Windows restarts.");
                        }
                        else
                        {
                            ShowError(p, L"It couldn't be set to be deleted.", error);
                        }
                    }
                    break;
                }
            }
        }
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
            Relayout(p);
        }
        return 0;

    case WM_DESTROY:
        Destroy(p);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        g_count--;
        if (g_host && g_host->closed)
            g_host->closed();
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

HWND Popup_Open(const WCHAR *path, BOOL folder)
{
    static BOOL registered;
    WCHAR title[MAX_PATH + 64];
    MONITORINFO monitor = { sizeof(monitor) };
    POINT cursor;
    Popup *p;
    HWND window;
    DWORD length;
    int width, x, y;

    if (!registered)
    {
        WNDCLASSEXW type = { sizeof(type) };

        type.lpfnWndProc = PopupProc;
        type.hInstance = GetModuleHandleW(NULL);
        type.hCursor = LoadCursorW(NULL, IDC_ARROW);
        type.lpszClassName = POPUP_CLASS;
        if (!RegisterClassExW(&type))
            return NULL;
        registered = TRUE;
    }

    if ((p = calloc(1, sizeof(*p))) == NULL)
        return NULL;

    length = GetFullPathNameW(path, ARRAYSIZE(p->path), p->path, NULL);
    if (!length || length >= ARRAYSIZE(p->path))
        wcsncpy_s(p->path, ARRAYSIZE(p->path), path, _TRUNCATE);
    /* "C:\Docs\" is the folder "C:\Docs". */
    length = (DWORD)wcslen(p->path);
    if (length > 3 && p->path[length - 1] == L'\\')
        p->path[length - 1] = 0;
    {
        DWORD attributes = GetFileAttributesW(p->path);
        p->folder = folder || (attributes != INVALID_FILE_ATTRIBUTES &&
                               (attributes & FILE_ATTRIBUTE_DIRECTORY));
    }
    wcsncpy_s(p->name, ARRAYSIZE(p->name), Files_Name(p->path), _TRUNCATE);

    /* Next to where the right-click was */
    GetCursorPos(&cursor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &monitor);
    width = MulDiv(POPUP_WIDTH + 20, (int)GetDpiForSystem(), 96);
    x = min(cursor.x + 12, monitor.rcWork.right - width);
    x = max(x, monitor.rcWork.left);
    y = max(monitor.rcWork.top, cursor.y - MulDiv(60, (int)GetDpiForSystem(), 96));

    _snwprintf_s(title, ARRAYSIZE(title), _TRUNCATE, L"What's using %s?", p->name);
    window = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_APPWINDOW, POPUP_CLASS, title,
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                             x, y, width, 300, NULL, NULL, GetModuleHandleW(NULL), p);
    if (!window)
    {
        free(p);
        return NULL;
    }
    g_count++;
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    FocusFirst(p);
    return window;
}

BOOL Popup_IsDialogMessage(MSG *message)
{
    HWND root = message->hwnd ? GetAncestor(message->hwnd, GA_ROOT) : NULL;
    WCHAR name[64];

    if (!root || !GetClassNameW(root, name, ARRAYSIZE(name)) || wcscmp(name, POPUP_CLASS) != 0)
        return FALSE;
    return IsDialogMessageW(root, message);
}

#undef S
