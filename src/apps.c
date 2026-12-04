/*
 * App names, icons, signatures and restarting. See apps.h.
 */
#include "apps.h"
#include "describe.h"

#include <winternl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <restartmanager.h>
#include <wintrust.h>
#include <softpub.h>
#include <mscat.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define APP_BUCKETS 1024

#ifndef NT_SUCCESS
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#endif

typedef struct AppNode
{
    struct AppNode *next;
    AppInfo info;
} AppNode;

typedef struct ServiceEntry
{
    DWORD pid;
    WCHAR *displayName;
} ServiceEntry;

typedef struct ParentEntry
{
    DWORD pid, parentPid;
    WCHAR name[MAX_PATH];
} ParentEntry;

typedef struct IconEntry
{
    WCHAR *path;
    int    size;
    HICON  icon;
    BOOL   owned; /* FALSE for the shared stock icon */
} IconEntry;

static AppNode *g_apps[APP_BUCKETS];
static ServiceEntry *g_services;
static size_t g_serviceCount;
static ParentEntry *g_parents;
static size_t g_parentCount;
static IconEntry *g_icons;
static size_t g_iconCount, g_iconCapacity;

/* ------------------------------------------------------------------------ */
/* Snapshots                                                                 */
/* ------------------------------------------------------------------------ */

static void FreeServices(void)
{
    size_t i;

    for (i = 0; i < g_serviceCount; i++)
        free(g_services[i].displayName);
    free(g_services);
    g_services = NULL;
    g_serviceCount = 0;
}

static void LoadServices(void)
{
    SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    ENUM_SERVICE_STATUS_PROCESSW *list;
    DWORD needed = 0, count = 0, resume = 0, i;
    BYTE *buffer = NULL;

    FreeServices();
    if (!manager)
        return;

    EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, NULL, 0,
                          &needed, &count, &resume, NULL);
    if (needed && (buffer = malloc(needed + 1024)) != NULL)
    {
        resume = 0;
        if (EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                                  buffer, needed + 1024, &needed, &count, &resume, NULL) &&
            (g_services = calloc(count ? count : 1, sizeof(*g_services))) != NULL)
        {
            list = (ENUM_SERVICE_STATUS_PROCESSW *)buffer;
            for (i = 0; i < count; i++)
            {
                if (!list[i].ServiceStatusProcess.dwProcessId)
                    continue;
                g_services[g_serviceCount].pid = list[i].ServiceStatusProcess.dwProcessId;
                g_services[g_serviceCount].displayName = _wcsdup(list[i].lpDisplayName ?
                                                                 list[i].lpDisplayName : L"");
                if (g_services[g_serviceCount].displayName)
                    g_serviceCount++;
            }
        }
    }
    free(buffer);
    CloseServiceHandle(manager);
}

static void LoadParents(void)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry = { sizeof(entry) };
    size_t capacity = 512;

    free(g_parents);
    g_parents = NULL;
    g_parentCount = 0;
    if (snapshot == INVALID_HANDLE_VALUE)
        return;

    g_parents = malloc(capacity * sizeof(*g_parents));
    if (g_parents && Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (g_parentCount == capacity)
            {
                ParentEntry *grown = realloc(g_parents, capacity * 2 * sizeof(*grown));
                if (!grown)
                    break;
                g_parents = grown;
                capacity *= 2;
            }
            g_parents[g_parentCount].pid = entry.th32ProcessID;
            g_parents[g_parentCount].parentPid = entry.th32ParentProcessID;
            wcsncpy_s(g_parents[g_parentCount].name, MAX_PATH, entry.szExeFile, _TRUNCATE);
            g_parentCount++;
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

void App_Begin(void)
{
    LoadServices();
    LoadParents();
}

static const ParentEntry *FindProcess(DWORD pid)
{
    size_t i;

    for (i = 0; i < g_parentCount; i++)
    {
        if (g_parents[i].pid == pid)
            return &g_parents[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* Names                                                                     */
/* ------------------------------------------------------------------------ */

static BOOL QueryVersionString(const BYTE *data, const WCHAR *name, WCHAR *text, size_t length)
{
    struct { WORD language, codePage; } *translations;
    UINT size = 0, i;
    WCHAR query[128];
    WCHAR *value;

    /* The file's own language first, then US English, then neutral. */
    if (VerQueryValueW(data, L"\\VarFileInfo\\Translation", (void **)&translations, &size))
    {
        for (i = 0; i < size / sizeof(*translations); i++)
        {
            swprintf_s(query, ARRAYSIZE(query), L"\\StringFileInfo\\%04x%04x\\%s",
                       translations[i].language, translations[i].codePage, name);
            if (VerQueryValueW(data, query, (void **)&value, &size) && size > 1 && value[0])
            {
                wcsncpy_s(text, length, value, _TRUNCATE);
                return TRUE;
            }
        }
    }
    swprintf_s(query, ARRAYSIZE(query), L"\\StringFileInfo\\040904b0\\%s", name);
    if (VerQueryValueW(data, query, (void **)&value, &size) && size > 1 && value[0])
    {
        wcsncpy_s(text, length, value, _TRUNCATE);
        return TRUE;
    }
    return FALSE;
}

static void LoadVersionInfo(AppInfo *app, WCHAR *description, size_t length)
{
    DWORD handle = 0, size;
    BYTE *data;

    description[0] = 0;
    if (!app->path[0] || (size = GetFileVersionInfoSizeExW(FILE_VER_GET_NEUTRAL, app->path,
                                                            &handle)) == 0)
        return;
    if ((data = malloc(size)) == NULL)
        return;
    if (GetFileVersionInfoExW(FILE_VER_GET_NEUTRAL, app->path, 0, size, data))
    {
        QueryVersionString(data, L"FileDescription", description, length);
        QueryVersionString(data, L"CompanyName", app->company, ARRAYSIZE(app->company));
    }
    free(data);
}

static void TrimSpaces(WCHAR *text)
{
    size_t length = wcslen(text);

    while (length && iswspace(text[length - 1]))
        text[--length] = 0;
}

static void LoadInfo(AppInfo *app, const FindResult *r)
{
    WCHAR description[256], shortName[128];
    const ParentEntry *parent;
    HANDLE process;
    DWORD size, services = 0;
    size_t i;
    const WCHAR *service = NULL;

    app->pid = r->pid;
    app->createTime = r->processCreateTime;
    wcsncpy_s(app->exeName, ARRAYSIZE(app->exeName), r->processName, _TRUNCATE);
    Describe_ShortName(r->processName, shortName, ARRAYSIZE(shortName));

    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r->pid);
    if (process)
    {
        size = ARRAYSIZE(app->path);
        if (!QueryFullProcessImageNameW(process, 0, app->path, &size))
            app->path[0] = 0;
        CloseHandle(process);
    }

    LoadVersionInfo(app, description, ARRAYSIZE(description));
    TrimSpaces(description);
    TrimSpaces(app->company);

    for (i = 0; i < g_serviceCount; i++)
    {
        if (g_services[i].pid == r->pid)
        {
            if (!service)
                service = g_services[i].displayName;
            services++;
        }
    }

    app->critical = Find_IsCriticalProcess(r);
    app->endError = Find_CanEndProcess(r);
    app->shell = app->endError == FIND_ERROR_SHELL;

    if (service)
    {
        app->service = TRUE;
        if (services > 1)
            _snwprintf_s(app->name, ARRAYSIZE(app->name), _TRUNCATE, L"%s + %lu more", service,
                         services - 1);
        else
            wcsncpy_s(app->name, ARRAYSIZE(app->name), service, _TRUNCATE);
    }
    else if (app->shell || _wcsicmp(r->processName, L"explorer.exe") == 0)
    {
        wcscpy_s(app->name, ARRAYSIZE(app->name), L"File Explorer");
    }
    else if (r->pid == 4)
    {
        wcscpy_s(app->name, ARRAYSIZE(app->name), L"Windows (System)");
    }
    else if (description[0] && _wcsicmp(description, r->processName) != 0 &&
             _wcsicmp(description, shortName) != 0)
    {
        wcsncpy_s(app->name, ARRAYSIZE(app->name), description, _TRUNCATE);
    }
    else
    {
        wcsncpy_s(app->name, ARRAYSIZE(app->name), shortName[0] ? shortName : r->processName,
                  _TRUNCATE);
    }

    parent = FindProcess(r->pid);
    if (parent)
    {
        const ParentEntry *grand = FindProcess(parent->parentPid);

        app->parentPid = parent->parentPid;
        if (grand && parent->parentPid)
            wcsncpy_s(app->parentName, ARRAYSIZE(app->parentName), grand->name, _TRUNCATE);
    }
}

static size_t Bucket(DWORD pid, ULONGLONG createTime)
{
    return (size_t)((pid / 4) ^ (DWORD)(createTime >> 7)) % APP_BUCKETS;
}

AppInfo *App_Get(const FindResult *r)
{
    size_t bucket = Bucket(r->pid, r->processCreateTime);
    AppNode *node;

    for (node = g_apps[bucket]; node; node = node->next)
    {
        if (node->info.pid == r->pid && node->info.createTime == r->processCreateTime)
            return &node->info;
    }

    if ((node = calloc(1, sizeof(*node))) == NULL)
        return NULL;
    LoadInfo(&node->info, r);
    node->next = g_apps[bucket];
    g_apps[bucket] = node;
    return &node->info;
}

/* ------------------------------------------------------------------------ */
/* Restart Manager                                                           */
/* ------------------------------------------------------------------------ */

static FILETIME ToFileTime(ULONGLONG value)
{
    FILETIME time;

    time.dwLowDateTime = (DWORD)value;
    time.dwHighDateTime = (DWORD)(value >> 32);
    return time;
}

void App_LoadRestart(AppInfo **apps, int count)
{
    WCHAR key[CCH_RM_SESSION_KEY + 1] = L"";
    RM_UNIQUE_PROCESS *processes;
    RM_PROCESS_INFO *list = NULL;
    UINT needed = 0, listed = 0, i;
    DWORD session, reasons = 0;
    int j, wanted = 0;

    if (count <= 0 || (processes = calloc((size_t)count, sizeof(*processes))) == NULL)
        return;

    for (j = 0; j < count; j++)
    {
        if (apps[j] && !apps[j]->restartLoaded)
        {
            processes[wanted].dwProcessId = apps[j]->pid;
            processes[wanted].ProcessStartTime = ToFileTime(apps[j]->createTime);
            wanted++;
        }
    }

    if (wanted && RmStartSession(&session, 0, key) == ERROR_SUCCESS)
    {
        if (RmRegisterResources(session, 0, NULL, (UINT)wanted, processes, 0, NULL) == ERROR_SUCCESS &&
            RmGetList(session, &needed, &listed, NULL, &reasons) == ERROR_MORE_DATA && needed)
        {
            listed = needed;
            list = calloc(needed, sizeof(*list));
            if (list && RmGetList(session, &needed, &listed, list, &reasons) == ERROR_SUCCESS)
            {
                for (i = 0; i < listed; i++)
                {
                    ULONGLONG start = ((ULONGLONG)list[i].Process.ProcessStartTime.dwHighDateTime << 32) |
                                      list[i].Process.ProcessStartTime.dwLowDateTime;

                    for (j = 0; j < count; j++)
                    {
                        if (apps[j] && apps[j]->pid == list[i].Process.dwProcessId &&
                            apps[j]->createTime == start)
                            apps[j]->restartable = list[i].bRestartable &&
                                                   list[i].ApplicationType != RmCritical;
                    }
                }
            }
            free(list);
        }
        RmEndSession(session);
    }

    for (j = 0; j < count; j++)
    {
        if (apps[j])
            apps[j]->restartLoaded = TRUE;
    }
    free(processes);
}

DWORD App_Restart(DWORD pid, ULONGLONG createTime)
{
    WCHAR key[CCH_RM_SESSION_KEY + 1] = L"";
    RM_UNIQUE_PROCESS process;
    DWORD session, error;

    process.dwProcessId = pid;
    process.ProcessStartTime = ToFileTime(createTime);

    error = RmStartSession(&session, 0, key);
    if (error != ERROR_SUCCESS)
        return error;

    error = RmRegisterResources(session, 0, NULL, 1, &process, 0, NULL);
    /* Only apps that Windows can start again: nothing is ever forced. */
    if (error == ERROR_SUCCESS)
        error = RmShutdown(session, RmShutdownOnlyRegistered, NULL);
    if (error == ERROR_SUCCESS)
        error = RmRestart(session, 0, NULL);

    RmEndSession(session);
    return error;
}

/* ------------------------------------------------------------------------ */
/* Icons                                                                     */
/* ------------------------------------------------------------------------ */

HICON App_Icon(const AppInfo *app, int size)
{
    const WCHAR *path = app && app->path[0] ? app->path : L"";
    HICON icon = NULL;
    BOOL owned = TRUE;
    size_t i;

    for (i = 0; i < g_iconCount; i++)
    {
        if (g_icons[i].size == size && _wcsicmp(g_icons[i].path, path) == 0)
            return g_icons[i].icon;
    }

    if (path[0] && FAILED(SHDefExtractIconW(path, 0, 0, &icon, NULL, MAKELONG(size, size))))
        icon = NULL;
    if (!icon)
    {
        SHSTOCKICONINFO stock = { sizeof(stock) };

        if (SUCCEEDED(SHGetStockIconInfo(SIID_APPLICATION, SHGSI_ICON | SHGSI_LARGEICON, &stock)))
            icon = stock.hIcon;
    }

    if (g_iconCount == g_iconCapacity)
    {
        size_t capacity = g_iconCapacity ? g_iconCapacity * 2 : 64;
        IconEntry *grown = realloc(g_icons, capacity * sizeof(*grown));

        if (!grown)
            return icon; /* leaks one icon, rather than failing to draw */
        g_icons = grown;
        g_iconCapacity = capacity;
    }
    g_icons[g_iconCount].path = _wcsdup(path);
    if (!g_icons[g_iconCount].path)
        return icon;
    g_icons[g_iconCount].size = size;
    g_icons[g_iconCount].icon = icon;
    g_icons[g_iconCount].owned = owned;
    g_iconCount++;
    return icon;
}

void App_Stop(void)
{
    size_t i;

    for (i = 0; i < g_iconCount; i++)
    {
        if (g_icons[i].icon && g_icons[i].owned)
            DestroyIcon(g_icons[i].icon);
        free(g_icons[i].path);
    }
    free(g_icons);
    g_icons = NULL;
    g_iconCount = g_iconCapacity = 0;
    FreeServices();
    free(g_parents);
    g_parents = NULL;
    g_parentCount = 0;
    /* The apps themselves are left for Windows to free: a signature check
     * may still be writing to one. */
}

/* ------------------------------------------------------------------------ */
/* Command line                                                              */
/* ------------------------------------------------------------------------ */

#define PROCESS_COMMAND_LINE_INFORMATION 60

BOOL App_CommandLine(const AppInfo *app, WCHAR *text, size_t length)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, app->pid);
    FILETIME created, exited, kernel, user;
    ULONG size = 0;
    BYTE *buffer;
    BOOL ok = FALSE;

    if (!process)
        return FALSE;

    /* The PID could have been reused since the search. */
    if (GetProcessTimes(process, &created, &exited, &kernel, &user) &&
        (((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime) == app->createTime)
    {
        NtQueryInformationProcess(process, (PROCESSINFOCLASS)PROCESS_COMMAND_LINE_INFORMATION,
                                  NULL, 0, &size);
        if (size >= sizeof(UNICODE_STRING) && size < 1024 * 1024 &&
            (buffer = malloc(size)) != NULL)
        {
            if (NT_SUCCESS(NtQueryInformationProcess(process,
                                                     (PROCESSINFOCLASS)PROCESS_COMMAND_LINE_INFORMATION,
                                                     buffer, size, &size)))
            {
                const UNICODE_STRING *line = (const UNICODE_STRING *)buffer;
                size_t count = line->Length / sizeof(WCHAR);

                if (line->Buffer && count < length)
                {
                    memcpy(text, line->Buffer, count * sizeof(WCHAR));
                    text[count] = 0;
                    ok = TRUE;
                }
                else if (line->Buffer && length > 4)
                {
                    memcpy(text, line->Buffer, (length - 4) * sizeof(WCHAR));
                    wcscpy_s(text + length - 4, 4, L"...");
                    ok = TRUE;
                }
            }
            free(buffer);
        }
    }
    CloseHandle(process);
    return ok;
}

/* ------------------------------------------------------------------------ */
/* Signatures                                                                */
/* ------------------------------------------------------------------------ */

typedef struct SignJob
{
    AppInfo *app;
    WCHAR    path[MAX_PATH * 2];
    HWND     window;
    UINT     message;
} SignJob;

static void GetSigner(HANDLE state, WCHAR *signer, size_t length)
{
    CRYPT_PROVIDER_DATA *data = WTHelperProvDataFromStateData(state);
    CRYPT_PROVIDER_SGNR *sgnr = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : NULL;
    CRYPT_PROVIDER_CERT *cert = sgnr && sgnr->csCertChain ? WTHelperGetProvCertFromChain(sgnr, 0) : NULL;

    signer[0] = 0;
    if (cert && cert->pCert)
        CertGetNameStringW(cert->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, signer,
                           (DWORD)length);
}

static LONG RunTrust(WINTRUST_DATA *data, WCHAR *signer, size_t length)
{
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG status;

    data->cbStruct = sizeof(*data);
    data->dwUIChoice = WTD_UI_NONE;
    data->fdwRevocationChecks = WTD_REVOKE_NONE;
    data->dwStateAction = WTD_STATEACTION_VERIFY;
    /* Never goes to the internet. */
    data->dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;

    status = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, data);
    if (status == ERROR_SUCCESS)
        GetSigner(data->hWVTStateData, signer, length);

    data->dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, data);
    return status;
}

/* Windows' own files are usually signed in a catalog, not in the file. */
static LONG CheckCatalog(const WCHAR *path, const WCHAR *algorithm, WCHAR *signer, size_t length)
{
    HCATADMIN admin = NULL;
    HCATINFO catalog = NULL;
    HANDLE file;
    BYTE *hash = NULL;
    DWORD hashSize = 0, i;
    WCHAR *tag = NULL;
    LONG status = TRUST_E_NOSIGNATURE;

    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return (LONG)GetLastError();

    if (CryptCATAdminAcquireContext2(&admin, NULL, algorithm, NULL, 0) &&
        (CryptCATAdminCalcHashFromFileHandle2(admin, file, &hashSize, NULL, 0) ||
         GetLastError() == ERROR_INSUFFICIENT_BUFFER) &&
        hashSize && (hash = malloc(hashSize)) != NULL &&
        CryptCATAdminCalcHashFromFileHandle2(admin, file, &hashSize, hash, 0) &&
        (catalog = CryptCATAdminEnumCatalogFromHash(admin, hash, hashSize, 0, NULL)) != NULL)
    {
        CATALOG_INFO info = { sizeof(info) };

        if (CryptCATCatalogInfoFromContext(catalog, &info, 0) &&
            (tag = calloc(hashSize * 2 + 1, sizeof(WCHAR))) != NULL)
        {
            WINTRUST_CATALOG_INFO member = { sizeof(member) };
            WINTRUST_DATA data = { 0 };

            for (i = 0; i < hashSize; i++)
                swprintf_s(tag + i * 2, 3, L"%02X", hash[i]);

            member.pcwszCatalogFilePath = info.wszCatalogFile;
            member.pcwszMemberFilePath = path;
            member.pcwszMemberTag = tag;
            member.pbCalculatedFileHash = hash;
            member.cbCalculatedFileHash = hashSize;
            member.hMemberFile = file;
            member.hCatAdmin = admin;
            data.dwUnionChoice = WTD_CHOICE_CATALOG;
            data.pCatalog = &member;
            status = RunTrust(&data, signer, length);
        }
    }

    free(tag);
    if (catalog)
        CryptCATAdminReleaseCatalogContext(admin, catalog, 0);
    if (admin)
        CryptCATAdminReleaseContext(admin, 0);
    free(hash);
    CloseHandle(file);
    return status;
}

static unsigned __stdcall SignThread(void *parameter)
{
    SignJob *job = parameter;
    WINTRUST_FILE_INFO file = { sizeof(file) };
    WINTRUST_DATA data = { 0 };
    WCHAR signer[128] = L"";
    LONG status;

    file.pcwszFilePath = job->path;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    status = RunTrust(&data, signer, ARRAYSIZE(signer));

    if (status == TRUST_E_NOSIGNATURE || status == TRUST_E_SUBJECT_FORM_UNKNOWN ||
        status == TRUST_E_PROVIDER_UNKNOWN)
    {
        status = CheckCatalog(job->path, BCRYPT_SHA256_ALGORITHM, signer, ARRAYSIZE(signer));
        if (status != ERROR_SUCCESS)
            status = CheckCatalog(job->path, BCRYPT_SHA1_ALGORITHM, signer, ARRAYSIZE(signer));
    }

    wcscpy_s(job->app->signer, ARRAYSIZE(job->app->signer), signer);
    InterlockedExchange(&job->app->sign,
                        status == ERROR_SUCCESS ? SIGN_SIGNED :
                        status == TRUST_E_NOSIGNATURE ? SIGN_UNSIGNED : SIGN_FAILED);
    if (job->window)
        PostMessageW(job->window, job->message, 0, (LPARAM)job->app);
    free(job);
    return 0;
}

void App_CheckSignature(AppInfo *app, HWND window, UINT message)
{
    SignJob *job;
    HANDLE thread;

    if (app->sign != SIGN_UNKNOWN)
        return;
    if (!app->path[0])
    {
        InterlockedExchange(&app->sign, SIGN_FAILED);
        return;
    }
    if ((job = calloc(1, sizeof(*job))) == NULL)
        return;

    job->app = app;
    job->window = window;
    job->message = message;
    wcscpy_s(job->path, ARRAYSIZE(job->path), app->path);
    InterlockedExchange(&app->sign, SIGN_CHECKING);

    thread = (HANDLE)_beginthreadex(NULL, 0, SignThread, job, 0, NULL);
    if (thread)
    {
        CloseHandle(thread);
    }
    else
    {
        InterlockedExchange(&app->sign, SIGN_UNKNOWN);
        free(job);
    }
}
