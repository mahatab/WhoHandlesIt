/*
 * End-to-end tests for the search engine.
 *
 * The test starts a copy of itself ("--child") that opens a known set of
 * objects and reports their handle values, then searches for them from the
 * outside. The tests only close handles in, or end, processes that they
 * started. Registry tests use a private file, not the user's registry.
 */
#include "describe.h"
#include "engine.h"
#include "files.h"
#include "shell.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define SHARED_MAGIC 0x46494e44

typedef struct Shared
{
    DWORD magic, parentPid;
    ULONG_PTR file, event, unnamedEvent, mutex, section, key, process, thread,
              token, job, protectedEvent, inheritEvent, socket, staleEvent, pipe;
    ULONG_PTR dll, mappedImage, mappedFile;
    USHORT port;
} Shared;

static int g_passed, g_failed;

#define CHECK(condition, ...) \
    do { \
        if (condition) { g_passed++; printf("  ok    "); } \
        else { g_failed++; printf("  FAIL  "); } \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } while (0)

/* ------------------------------------------------------------------------ */
/* Child                                                                     */
/* ------------------------------------------------------------------------ */

static void ChildFail(const char *what)
{
    fprintf(stderr, "child: %s failed (error %lu)\n", what, GetLastError());
    ExitProcess(2);
}

#define REQUIRE(expression) do { if (!(expression)) ChildFail(#expression); } while (0)

static DWORD WINAPI BlockingRead(void *pipe)
{
    char byte;
    DWORD read;

    /* Nothing is ever written. This holds the file lock, so asking for the
     * name of this pipe hangs. */
    ReadFile(pipe, &byte, 1, &read, NULL);
    return 0;
}

static int RunChild(const WCHAR *tag)
{
    WCHAR name[MAX_PATH], directory[MAX_PATH], path[MAX_PATH];
    Shared *shared;
    HANDLE mapping, ready, command, done, mappedFile, client, reader;
    SECURITY_ATTRIBUTES inherit = { sizeof(inherit), NULL, TRUE };
    HKEY key;
    WSADATA wsa;
    SOCKET listener;
    struct sockaddr_in address = { 0 };
    int length = sizeof(address);
    DWORD written;
    HANDLE token, process, thread, waits[2];

    swprintf_s(name, MAX_PATH, L"Local\\%s-shared", tag);
    REQUIRE(mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name));
    REQUIRE(shared = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    swprintf_s(name, MAX_PATH, L"Local\\%s-ready", tag);
    REQUIRE(ready = OpenEventW(EVENT_ALL_ACCESS, FALSE, name));
    swprintf_s(name, MAX_PATH, L"Local\\%s-command", tag);
    REQUIRE(command = OpenEventW(EVENT_ALL_ACCESS, FALSE, name));
    swprintf_s(name, MAX_PATH, L"Local\\%s-done", tag);
    REQUIRE(done = OpenEventW(EVENT_ALL_ACCESS, FALSE, name));

    REQUIRE(GetTempPathW(MAX_PATH, directory));
    swprintf_s(path, MAX_PATH, L"%s%s-File.txt", directory, tag);
    shared->file = (ULONG_PTR)CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                                          CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    REQUIRE((HANDLE)shared->file != INVALID_HANDLE_VALUE);

    swprintf_s(name, MAX_PATH, L"Local\\%s-event", tag);
    REQUIRE(shared->event = (ULONG_PTR)CreateEventW(NULL, TRUE, FALSE, name));
    REQUIRE(shared->unnamedEvent = (ULONG_PTR)CreateEventW(NULL, TRUE, FALSE, NULL));
    swprintf_s(name, MAX_PATH, L"Local\\%s-mutex", tag);
    REQUIRE(shared->mutex = (ULONG_PTR)CreateMutexW(NULL, FALSE, name));
    swprintf_s(name, MAX_PATH, L"Local\\%s-protected", tag);
    REQUIRE(shared->protectedEvent = (ULONG_PTR)CreateEventW(NULL, TRUE, FALSE, name));
    REQUIRE(SetHandleInformation((HANDLE)shared->protectedEvent,
                                 HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE));
    swprintf_s(name, MAX_PATH, L"Local\\%s-inherit", tag);
    REQUIRE(shared->inheritEvent = (ULONG_PTR)CreateEventW(&inherit, TRUE, FALSE, name));
    swprintf_s(name, MAX_PATH, L"Local\\%s-stale", tag);
    REQUIRE(shared->staleEvent = (ULONG_PTR)CreateEventW(NULL, TRUE, FALSE, name));
    swprintf_s(name, MAX_PATH, L"Local\\%s-section", tag);
    REQUIRE(shared->section = (ULONG_PTR)CreateFileMappingW(INVALID_HANDLE_VALUE, NULL,
                                                            PAGE_READWRITE, 0, 4096, name));

    REQUIRE(RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_READ, &key) == ERROR_SUCCESS);
    shared->key = (ULONG_PTR)key;

    REQUIRE(process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId()));
    shared->process = (ULONG_PTR)process;
    REQUIRE(thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId()));
    shared->thread = (ULONG_PTR)thread;
    REQUIRE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
    shared->token = (ULONG_PTR)token;
    REQUIRE(shared->job = (ULONG_PTR)CreateJobObjectW(NULL, NULL));

    REQUIRE(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    REQUIRE((listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) != INVALID_SOCKET);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(bind(listener, (struct sockaddr *)&address, sizeof(address)) == 0);
    REQUIRE(listen(listener, 1) == 0);
    REQUIRE(getsockname(listener, (struct sockaddr *)&address, &length) == 0);
    shared->socket = (ULONG_PTR)listener;
    shared->port = ntohs(address.sin_port);

    /* A DLL, an image mapped without the loader, and a mapped data file. */
    REQUIRE(shared->dll = (ULONG_PTR)LoadLibraryW(L"winmm.dll"));
    REQUIRE(GetSystemDirectoryW(path, MAX_PATH));
    wcscat_s(path, MAX_PATH, L"\\dbghelp.dll");
    {
        HANDLE image = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                   NULL, OPEN_EXISTING, 0, NULL);
        HANDLE section;

        REQUIRE(image != INVALID_HANDLE_VALUE);
        REQUIRE(section = CreateFileMappingW(image, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, NULL));
        REQUIRE(shared->mappedImage = (ULONG_PTR)MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0));
        CloseHandle(section);
        CloseHandle(image);
    }

    swprintf_s(path, MAX_PATH, L"%s%s-Mapped.bin", directory, tag);
    mappedFile = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,
                             CREATE_ALWAYS, 0, NULL);
    REQUIRE(mappedFile != INVALID_HANDLE_VALUE);
    REQUIRE(WriteFile(mappedFile, "test", 4, &written, NULL));
    {
        HANDLE section = CreateFileMappingW(mappedFile, NULL, PAGE_READONLY, 0, 0, NULL);

        REQUIRE(section);
        REQUIRE(shared->mappedFile = (ULONG_PTR)MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0));
        CloseHandle(section);
        CloseHandle(mappedFile); /* only the mapping keeps it in use now */
    }

    /* A synchronous pipe with a read that never completes. */
    swprintf_s(name, MAX_PATH, L"\\\\.\\pipe\\%s-hang", tag);
    shared->pipe = (ULONG_PTR)CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT,
                                               1, 4096, 4096, 0, NULL);
    REQUIRE((HANDLE)shared->pipe != INVALID_HANDLE_VALUE);
    client = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    REQUIRE(client != INVALID_HANDLE_VALUE);
    REQUIRE(reader = CreateThread(NULL, 0, BlockingRead, (HANDLE)shared->pipe, 0, NULL));
    Sleep(300); /* let the read block */

    shared->magic = SHARED_MAGIC;
    SetEvent(ready);

    /* Wait for commands for as long as the parent is running: a fixed timeout
     * would change the results if the searches are slow. */
    waits[0] = command;
    REQUIRE(waits[1] = OpenProcess(SYNCHRONIZE, FALSE, shared->parentPid));

    /* First command: close one handle, to make the parent's result stale. */
    WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    CloseHandle((HANDLE)shared->staleEvent);
    SetEvent(done);

    /* Second command: exit. */
    WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    UnmapViewOfFile((void *)shared->mappedFile);
    DeleteFileW(path);
    TerminateProcess(GetCurrentProcess(), 0); /* skip waiting for the blocked read */
    return 0;
}

/* A helper with a window, or one that holds a file open:
 *   --helper <mode> <ready event> [file] */
static LRESULT CALLBACK HelperProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_CLOSE && GetWindowLongPtrW(window, GWLP_USERDATA))
        return 0; /* like an app that is asking about unsaved work */
    if (message == WM_DESTROY)
        PostQuitMessage(0);
    return DefWindowProcW(window, message, wParam, lParam);
}

static int RunHelper(int argc, WCHAR **argv)
{
    const WCHAR *mode = argv[2];
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[3]);
    WNDCLASSW windowClass = { 0 };
    HWND window;
    MSG message;

    REQUIRE(ready);

    if (argc == 5)
    {
        /* No FILE_SHARE_DELETE, so the file cannot be deleted. */
        REQUIRE(CreateFileW(argv[4], GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, 0, NULL) != INVALID_HANDLE_VALUE);
    }

    if (wcscmp(mode, L"none") == 0)
    {
        SetEvent(ready);
        Sleep(120000);
        return 3;
    }

    windowClass.lpfnWndProc = HelperProc;
    windowClass.hInstance = GetModuleHandleW(NULL);
    windowClass.lpszClassName = L"FindTestHelper";
    REQUIRE(RegisterClassW(&windowClass));

    /* Visible, but off screen, and never activated. */
    window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, windowClass.lpszClassName,
                             L"Test", WS_POPUP, -32000, -32000, 50, 50, NULL, NULL,
                             windowClass.hInstance, NULL);
    REQUIRE(window);
    if (wcscmp(mode, L"ignore") == 0)
        SetWindowLongPtrW(window, GWLP_USERDATA, 1);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    if (wcscmp(mode, L"busy") == 0)
        EnableWindow(window, FALSE);

    SetTimer(window, 1, 120000, NULL);
    SetEvent(ready);
    while (GetMessageW(&message, NULL, 0, 0) > 0)
    {
        if (message.message == WM_TIMER)
            return 3;
        DispatchMessageW(&message);
    }
    return 42;
}

/* ------------------------------------------------------------------------ */
/* Parent                                                                    */
/* ------------------------------------------------------------------------ */

static FindSearch *Search(const WCHAR *text, const WCHAR *type, BOOL matchCase)
{
    FindOptions options = { text, type, matchCase, NULL };
    ULONGLONG start = GetTickCount64();
    FindSearch *search = Find_Start(&options, NULL, 0);

    if (!search || !Find_Wait(search, 90000))
    {
        printf("  FAIL  search for \"%ls\" did not finish\n", text);
        exit(1);
    }

    printf("[search \"%ls\" type=%ls: %zu results, %ld timed out, %llu ms]\n", text,
           type ? type : L"Everything", Find_Count(search), Find_TimeoutCount(search),
           GetTickCount64() - start);
    if (Find_Error(search) != ERROR_SUCCESS)
        CHECK(FALSE, "search error %lu", Find_Error(search));
    return search;
}

static const FindResult *Locate(FindSearch *search, DWORD pid, FindKind kind, ULONG_PTR handle)
{
    size_t i, count = Find_Count(search);

    for (i = 0; i < count; i++)
    {
        const FindResult *r = Find_Get(search, i);
        if (r->pid == pid && r->kind == kind && r->handle == handle)
            return r;
    }
    return NULL;
}

static void Expect(FindSearch *search, DWORD pid, FindKind kind, ULONG_PTR handle,
                   const WCHAR *type, const WCHAR *nameContains)
{
    const FindResult *r = Locate(search, pid, kind, handle);

    CHECK(r && wcscmp(r->typeName, type) == 0 && wcsstr(r->name, nameContains),
          "%ls 0x%llx -> %ls", type, (ULONGLONG)handle, r ? r->name : L"(not found)");
}

static HANDLE CreateNamedEvent(const WCHAR *tag, const WCHAR *suffix)
{
    WCHAR name[MAX_PATH];

    swprintf_s(name, MAX_PATH, L"Local\\%s-%s", tag, suffix);
    return CreateEventW(NULL, FALSE, FALSE, name);
}

static BOOL EventExists(const WCHAR *tag, const WCHAR *suffix)
{
    WCHAR name[MAX_PATH];
    HANDLE event;

    swprintf_s(name, MAX_PATH, L"Local\\%s-%s", tag, suffix);
    event = OpenEventW(SYNCHRONIZE, FALSE, name);
    if (event)
        CloseHandle(event);
    return event != NULL;
}

static FindSearch *SearchExact(const WCHAR *path)
{
    FindOptions options = { 0 };
    FindSearch *search;

    options.path = path;
    search = Find_Start(&options, NULL, 0);
    if (!search || !Find_Wait(search, 90000))
    {
        printf("  FAIL  exact search did not finish\n");
        exit(1);
    }
    if (Find_Error(search) != ERROR_SUCCESS)
        CHECK(FALSE, "search error %lu", Find_Error(search));
    return search;
}

/* Starts a helper, and describes it as a search would. */
static HANDLE StartHelper(const WCHAR *mode, const WCHAR *file, FindResult *result)
{
    static int number;
    WCHAR path[MAX_PATH], event[64], commandLine[2048];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    FILETIME created, exited, kernel, user;
    HANDLE waits[2];

    swprintf_s(event, ARRAYSIZE(event), L"Local\\FindHelper-%lu-%d", GetCurrentProcessId(), ++number);
    waits[0] = CreateEventW(NULL, TRUE, FALSE, event);
    GetModuleFileNameW(NULL, path, MAX_PATH);
    swprintf_s(commandLine, ARRAYSIZE(commandLine), file ? L"\"%s\" --helper %s %s \"%s\""
                                                         : L"\"%s\" --helper %s %s",
               path, mode, event, file);

    /* Without a console, so that the only window is its own. */
    if (!CreateProcessW(path, commandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL,
                        &startup, &process))
    {
        printf("  FAIL  helper did not start (error %lu)\n", GetLastError());
        exit(1);
    }
    CloseHandle(process.hThread);

    waits[1] = process.hProcess;
    if (WaitForMultipleObjects(2, waits, FALSE, 30000) != WAIT_OBJECT_0)
    {
        printf("  FAIL  helper was not ready\n");
        TerminateProcess(process.hProcess, 1);
        exit(1);
    }
    CloseHandle(waits[0]);

    ZeroMemory(result, sizeof(*result));
    GetProcessTimes(process.hProcess, &created, &exited, &kernel, &user);
    result->pid = process.dwProcessId;
    result->processCreateTime = ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
    return process.hProcess;
}

static void StopHelper(HANDLE process)
{
    TerminateProcess(process, 1);
    WaitForSingleObject(process, 5000);
    CloseHandle(process);
}

static BOOL IsRunning(HANDLE process)
{
    return WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
}

static void ExpectPath(const WCHAR *description, const WCHAR *path, DWORD pid, DWORD otherPid)
{
    FindSearch *search = SearchExact(path);
    size_t i, found = 0, other = 0;

    for (i = 0; i < Find_Count(search); i++)
    {
        if (Find_Get(search, i)->pid == pid)
            found++;
        if (Find_Get(search, i)->pid == otherPid)
            other++;
    }
    CHECK(found == 1 && other == 0 && Find_Count(search) == 1, "%ls: only the right file (%zu results)",
          description, Find_Count(search));
    Find_Free(search);
}

static BOOL WriteTestFile(const WCHAR *path)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);

    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    return file != INVALID_HANDLE_VALUE;
}

static void RunFileTests(void)
{
    WCHAR temp[MAX_PATH], folder[MAX_PATH], doc[MAX_PATH], docx[MAX_PATH], text[MAX_PATH + 32];
    WCHAR stream[MAX_PATH + 16], link[MAX_PATH];
    FindResult docHelper, docxHelper;
    HANDLE docProcess, docxProcess, streamFile;
    FindSearch *search;
    DWORD error, length;
    size_t i;

    printf("\nExact file search\n");
    GetTempPathW(MAX_PATH, text);
    GetLongPathNameW(text, temp, MAX_PATH);
    /* Spaces, an accent and Japanese characters */
    swprintf_s(folder, MAX_PATH, L"%sFind Test %lu \u00e9\u65e5\u672c", temp, GetCurrentProcessId());
    CreateDirectoryW(folder, NULL);
    swprintf_s(doc, MAX_PATH, L"%s\\my test file.doc", folder);
    swprintf_s(docx, MAX_PATH, L"%s\\my test file.docx", folder);
    if (!WriteTestFile(doc) || !WriteTestFile(docx))
    {
        CHECK(FALSE, "test files could not be created (error %lu)", GetLastError());
        return;
    }
    docProcess = StartHelper(L"none", doc, &docHelper);
    docxProcess = StartHelper(L"none", docx, &docxHelper);

    ExpectPath(L".doc, not .docx", doc, docHelper.pid, docxHelper.pid);
    ExpectPath(L".docx, not .doc", docx, docxHelper.pid, docHelper.pid);
    wcscpy_s(text, ARRAYSIZE(text), doc);
    CharUpperW(text);
    ExpectPath(L"different case", text, docHelper.pid, docxHelper.pid);
    swprintf_s(text, ARRAYSIZE(text), L"\\\\?\\%s", doc);
    ExpectPath(L"\\\\?\\ prefix", text, docHelper.pid, docxHelper.pid);
    swprintf_s(text, ARRAYSIZE(text), L"%s\\x\\..\\.\\my test file.doc", folder);
    ExpectPath(L"dots in the path", text, docHelper.pid, docxHelper.pid);

    length = GetShortPathNameW(doc, text, ARRAYSIZE(text));
    if (length && length < ARRAYSIZE(text) && _wcsicmp(text, doc) != 0)
        ExpectPath(L"short (8.3) name", text, docHelper.pid, docxHelper.pid);
    else
        printf("  skip  short names are turned off here\n");

    swprintf_s(link, MAX_PATH, L"%s\\link.doc", folder);
    if (CreateSymbolicLinkW(link, doc, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE))
    {
        ExpectPath(L"symbolic link", link, docHelper.pid, docxHelper.pid);
        DeleteFileW(link);
    }
    else
    {
        printf("  skip  symbolic links need Developer Mode or admin rights\n");
    }

    swprintf_s(text, ARRAYSIZE(text), L"%s\\missing.doc", folder);
    search = SearchExact(text);
    CHECK(Find_Count(search) == 0, "a file that does not exist has no results");
    Find_Free(search);
    search = SearchExact(folder);
    CHECK(Find_Count(search) == 0, "a folder does not match the files in it");
    Find_Free(search);

    printf("\nFolder search\n");
    {
        FindOptions options = { 0 };
        WCHAR similar[MAX_PATH], slash[MAX_PATH + 2];
        BOOL foundDoc = FALSE, foundDocx = FALSE, foundOther = FALSE;
        HANDLE otherFile;

        /* "...Test 123 2" starts like the folder, but is not inside it. */
        swprintf_s(similar, MAX_PATH, L"%s2", folder);
        CreateDirectoryW(similar, NULL);
        swprintf_s(text, ARRAYSIZE(text), L"%s\\other.txt", similar);
        otherFile = CreateFileW(text, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);

        options.path = folder;
        options.folder = TRUE;
        search = Find_Start(&options, NULL, 0);
        if (search)
            Find_Wait(search, INFINITE);
        for (i = 0; search && i < Find_Count(search); i++)
        {
            const FindResult *r = Find_Get(search, i);

            foundDoc |= r->pid == docHelper.pid;
            foundDocx |= r->pid == docxHelper.pid;
            foundOther |= r->pid == GetCurrentProcessId() && _wcsicmp(r->name, text) == 0;
        }
        CHECK(search && foundDoc && foundDocx, "both files inside the folder are found");
        CHECK(search && !foundOther, "a folder whose name only starts the same is left out");
        Find_Free(search);

        swprintf_s(slash, ARRAYSIZE(slash), L"%s\\", folder);
        options.path = slash;
        search = Find_Start(&options, NULL, 0);
        if (search)
            Find_Wait(search, INFINITE);
        foundDoc = FALSE;
        for (i = 0; search && i < Find_Count(search); i++)
            foundDoc |= Find_Get(search, i)->pid == docHelper.pid;
        CHECK(search && foundDoc, "a folder ending in \\ works the same");
        Find_Free(search);

        printf("\nIs it free?\n");
        CHECK(Files_Probe(folder, TRUE) == FS_UNKNOWN, "a folder is not checked directly");
        CHECK(Files_Probe(text, FALSE) == FS_IN_USE, "a file that is open is in use");
        if (otherFile != INVALID_HANDLE_VALUE)
            CloseHandle(otherFile);
        CHECK(Files_Probe(text, FALSE) == FS_FREE, "once closed, it is free");
        otherFile = CreateFileW(text, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, 0, NULL);
        CHECK(Files_Probe(text, FALSE) == FS_IN_USE, "open with full sharing is still in use");
        if (otherFile != INVALID_HANDLE_VALUE)
            CloseHandle(otherFile);
        otherFile = CreateFileW(text, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(Files_Probe(text, FALSE) == FS_FREE, "open only for its attributes does not count");
        if (otherFile != INVALID_HANDLE_VALUE)
            CloseHandle(otherFile);
        DeleteFileW(text);
        CHECK(Files_Probe(text, FALSE) == FS_GONE, "a deleted file is gone");
        RemoveDirectoryW(similar);
    }

    swprintf_s(stream, ARRAYSIZE(stream), L"%s:extra", docx);
    streamFile = CreateFileW(stream, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (streamFile != INVALID_HANDLE_VALUE)
    {
        BOOL found = FALSE;

        search = SearchExact(docx);
        for (i = 0; i < Find_Count(search); i++)
        {
            if (Find_Get(search, i)->pid == GetCurrentProcessId())
                found = TRUE;
        }
        CHECK(found, "an open stream of the file is found");
        Find_Free(search);
        CloseHandle(streamFile);
    }

    /* Only a section refers to this file: its handle is closed, and nothing
     * is mapped. Normal searches show the section's size instead. */
    {
        HANDLE section = NULL;
        BOOL found = FALSE;

        swprintf_s(text, ARRAYSIZE(text), L"%s\\section only.bin", folder);
        streamFile = CreateFileW(text, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (streamFile != INVALID_HANDLE_VALUE)
        {
            section = CreateFileMappingW(streamFile, NULL, PAGE_READWRITE, 0, 4096, NULL);
            CloseHandle(streamFile);
        }
        search = SearchExact(text);
        for (i = 0; i < Find_Count(search); i++)
        {
            const FindResult *r = Find_Get(search, i);
            if (r->pid == GetCurrentProcessId() && r->handle == (ULONG_PTR)section &&
                wcscmp(r->typeName, L"Section") == 0 && _wcsicmp(r->name, text) == 0)
                found = TRUE;
        }
        CHECK(section && found, "a section that refers to the file is found");
        Find_Free(search);
        if (section)
            CloseHandle(section);
        DeleteFileW(text);
    }

    printf("\nReleasing a file so that it can be deleted\n");
    CHECK(!DeleteFileW(doc) && GetLastError() == ERROR_SHARING_VIOLATION, "cannot be deleted before");
    search = SearchExact(doc);
    error = Find_Count(search) == 1 ? Find_CloseHandle(Find_Get(search, 0)) : ERROR_NOT_FOUND;
    CHECK(error == ERROR_SUCCESS && IsRunning(docProcess), "handle closed, app still running (error %lu)",
          error);
    Find_Free(search);
    CHECK(DeleteFileW(doc), "closing the handle lets it be deleted");

    CHECK(!DeleteFileW(docx) && GetLastError() == ERROR_SHARING_VIOLATION,
          "the other file cannot be deleted before");
    search = SearchExact(docx);
    error = Find_Count(search) == 1 ? Find_ForceExit(Find_Get(search, 0)) : ERROR_NOT_FOUND;
    CHECK(error == ERROR_SUCCESS && !IsRunning(docxProcess), "force closed from a result (error %lu)",
          error);
    Find_Free(search);
    CHECK(DeleteFileW(docx), "ending the app lets it be deleted");

    StopHelper(docProcess);
    StopHelper(docxProcess);
    CHECK(RemoveDirectoryW(folder), "test folder removed");
}

static void RunExitTests(void)
{
    FindResult helper, other;
    HANDLE process, wait = NULL;
    DWORD error, code = 0, shellPid = 0;
    FILETIME created, exited, kernel, user;
    PROCESSENTRY32W entry = { sizeof(entry) };
    HANDLE snapshot;

    printf("\nExiting an app\n");
    process = StartHelper(L"close", NULL, &helper);
    CHECK(Find_CanEndProcess(&helper) == ERROR_SUCCESS && IsRunning(process),
          "checking whether it can be ended does not end it");
    CHECK(Find_WindowState(helper.pid) == ERROR_SUCCESS, "a window to ask is found");

    other = helper;
    other.processCreateTime++;
    CHECK(Find_CanEndProcess(&other) == FIND_ERROR_STALE &&
          Find_RequestExit(&other, &wait) == FIND_ERROR_STALE && !wait &&
          Find_ForceExit(&other) == FIND_ERROR_STALE && IsRunning(process),
          "refused when the PID belongs to another process");

    error = Find_RequestExit(&helper, &wait);
    CHECK(error == ERROR_SUCCESS && wait && WaitForSingleObject(wait, 10000) == WAIT_OBJECT_0 &&
          GetExitCodeProcess(process, &code) && code == 42,
          "closes normally (error %lu, exit code %lu)", error, code);
    if (wait)
        CloseHandle(wait);
    CHECK(Find_CanEndProcess(&helper) == FIND_ERROR_STALE &&
          Find_ForceExit(&helper) == FIND_ERROR_STALE, "refused after it has exited");
    StopHelper(process);

    process = StartHelper(L"ignore", NULL, &helper);
    error = Find_RequestExit(&helper, &wait);
    CHECK(error == ERROR_SUCCESS && wait && WaitForSingleObject(wait, 2000) == WAIT_TIMEOUT,
          "an app that stays open is never forced");
    if (wait)
        CloseHandle(wait);
    error = Find_ForceExit(&helper);
    CHECK(error == ERROR_SUCCESS && !IsRunning(process), "force close ends it (error %lu)", error);
    StopHelper(process);

    process = StartHelper(L"none", NULL, &helper);
    CHECK(Find_RequestExit(&helper, &wait) == FIND_ERROR_NO_WINDOW && !wait && IsRunning(process),
          "an app with no window is left alone");
    CHECK(Find_WindowState(helper.pid) == FIND_ERROR_NO_WINDOW, "it is described as having no window");
    StopHelper(process);

    process = StartHelper(L"busy", NULL, &helper);
    CHECK(Find_WindowState(helper.pid) == FIND_ERROR_BUSY, "an open dialog is noticed before exiting");
    CHECK(Find_RequestExit(&helper, &wait) == FIND_ERROR_BUSY && !wait && IsRunning(process),
          "an app with a dialog open is left alone");
    StopHelper(process);

    printf("\nProcesses that must not be ended (only checked, never ended)\n");
    ZeroMemory(&other, sizeof(other));
    CHECK(Find_CanEndProcess(&other) == FIND_ERROR_BLOCKED, "PID 0");
    other.pid = 4;
    CHECK(Find_CanEndProcess(&other) == FIND_ERROR_BLOCKED, "PID 4");
    other.pid = GetCurrentProcessId();
    CHECK(Find_CanEndProcess(&other) == FIND_ERROR_BLOCKED, "itself");

    GetWindowThreadProcessId(GetShellWindow(), &shellPid);
    process = shellPid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shellPid) : NULL;
    if (process && GetProcessTimes(process, &created, &exited, &kernel, &user))
    {
        other.pid = shellPid;
        other.processCreateTime = ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
        CHECK(Find_CanEndProcess(&other) == FIND_ERROR_SHELL, "desktop and taskbar");
    }
    else
    {
        printf("  skip  the desktop process could not be opened\n");
    }
    if (process)
        CloseHandle(process);

    snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE)
    {
        BOOL more = Process32FirstW(snapshot, &entry);

        while (more && _wcsicmp(entry.szExeFile, L"csrss.exe") != 0)
            more = Process32NextW(snapshot, &entry);
        CloseHandle(snapshot);

        process = more ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID) : NULL;
        ZeroMemory(&other, sizeof(other));
        other.pid = more ? entry.th32ProcessID : 0;
        if (process && GetProcessTimes(process, &created, &exited, &kernel, &user))
            other.processCreateTime = ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
        error = Find_CanEndProcess(&other);
        CHECK(more && error != ERROR_SUCCESS && error != FIND_ERROR_STALE,
              "critical process csrss.exe (reason 0x%lx)", error);
        if (process)
            CloseHandle(process);
    }
}

static BOOL SameText(const WCHAR *a, const WCHAR *b)
{
    return (!a && !b) || (a && b && wcscmp(a, b) == 0);
}

/* Formats arguments, lets Windows split them, and parses them again. */
static void CheckRoundTrip(const WCHAR *text, const WCHAR *type, BOOL exact, BOOL matchCase)
{
    ShellArgs args = { SHELL_OPEN, text, type, exact, matchCase }, parsed = { SHELL_INVALID };
    WCHAR *formatted = Shell_FormatArgs(&args);
    WCHAR *commandLine = calloc(4096, sizeof(WCHAR));
    WCHAR **argv = NULL;
    int argc = 0;
    BOOL same = FALSE;

    if (formatted && commandLine)
    {
        swprintf_s(commandLine, 4096, L"app.exe%s", formatted);
        argv = CommandLineToArgvW(commandLine, &argc);
        if (argv)
        {
            parsed = Shell_ParseArgs(argc, argv);
            same = parsed.action == SHELL_OPEN && SameText(parsed.text, text) &&
                   SameText(parsed.type, type) && parsed.exact == exact &&
                   parsed.matchCase == matchCase;
            LocalFree(argv);
        }
    }
    CHECK(same, "survives:%ls", formatted ? formatted : L" (out of memory)");
    free(commandLine);
    free(formatted);
}

static ShellAction ParseAction(int argc, WCHAR *first, WCHAR *second)
{
    WCHAR *argv[3] = { L"app.exe", first, second };

    return Shell_ParseArgs(argc, argv).action;
}

static void CheckValue(HKEY root, const WCHAR *key, const WCHAR *name, const WCHAR *expected)
{
    WCHAR value[512] = L"";
    DWORD size = sizeof(value);
    LSTATUS error = RegGetValueW(root, key, name, RRF_RT_REG_SZ, NULL, value, &size);

    CHECK(error == ERROR_SUCCESS && wcscmp(value, expected) == 0, "%ls = %ls",
          name ? name : L"(default)", value);
}

static void RunShellTests(void)
{
    WCHAR *argv[2] = { L"app.exe", L"report.docx" };
    WCHAR folder[MAX_PATH], hive[MAX_PATH], pattern[MAX_PATH];
    WIN32_FIND_DATAW found;
    ShellArgs args;
    HKEY root, other;
    HANDLE find;
    LSTATUS error;
    BOOL hadMenu = Shell_HasMenu(HKEY_CURRENT_USER);

    printf("\nCommand line\n");
    args = Shell_ParseArgs(2, argv);
    CHECK(args.action == SHELL_OPEN && SameText(args.text, L"report.docx") && !args.exact,
          "plain text still works");
    args = Shell_ParseArgs(1, argv);
    CHECK(args.action == SHELL_OPEN && !args.text, "no arguments opens the window");
    CHECK(ParseAction(2, L"--register", NULL) == SHELL_REGISTER, "--register");
    CHECK(ParseAction(2, L"--unregister", NULL) == SHELL_UNREGISTER, "--unregister");
    CHECK(ParseAction(3, L"--register", L"x") == SHELL_INVALID, "--register with more is refused");
    CHECK(ParseAction(2, L"--file", NULL) == SHELL_INVALID, "--file without a path is refused");
    CHECK(ParseAction(3, L"--file", L"") == SHELL_INVALID, "--file with an empty path is refused");
    CHECK(ParseAction(2, L"--unknown", NULL) == SHELL_INVALID, "unknown options are refused");
    {
        WCHAR *folderArgs[4] = { L"app.exe", L"--folder", L"C:\\Docs", L"--window" };

        args = Shell_ParseArgs(4, folderArgs);
        CHECK(args.action == SHELL_OPEN && args.exact && args.folder && args.window &&
              SameText(args.text, L"C:\\Docs"), "--folder and --window");
        folderArgs[1] = L"--file";
        args = Shell_ParseArgs(3, folderArgs);
        CHECK(args.action == SHELL_OPEN && args.exact && !args.folder && !args.window,
              "--file is not a folder, and opens the popup");
    }

    CheckRoundTrip(L"C:\\My Docs\\test file.doc", NULL, TRUE, FALSE);
    CheckRoundTrip(L"C:\\folder\\", L"File", TRUE, FALSE);
    CheckRoundTrip(L"\\\\server\\share\\\u65e5\u672c & (1) %PATH%.doc", NULL, TRUE, FALSE);
    CheckRoundTrip(L"say \"hi\" \\\" \\\\\" end\\\\", L"ALPC Port", FALSE, TRUE);
    CheckRoundTrip(L"\"\"\"", NULL, FALSE, FALSE);
    CheckRoundTrip(L"--register", NULL, FALSE, FALSE);
    CheckRoundTrip(L"", NULL, FALSE, TRUE);
    CheckRoundTrip(NULL, L"Key", FALSE, TRUE);
    {
        ShellArgs folderArgs = { SHELL_OPEN, L"C:\\My Docs\\", NULL, TRUE, FALSE, TRUE, TRUE };
        WCHAR *formatted = Shell_FormatArgs(&folderArgs), line[512];
        WCHAR **split = NULL;
        int count = 0;
        BOOL same = FALSE;

        if (formatted)
        {
            swprintf_s(line, ARRAYSIZE(line), L"app.exe%s", formatted);
            split = CommandLineToArgvW(line, &count);
        }
        if (split)
        {
            ShellArgs parsed = Shell_ParseArgs(count, split);

            same = parsed.action == SHELL_OPEN && parsed.exact && parsed.folder && parsed.window &&
                   SameText(parsed.text, L"C:\\My Docs\\");
            LocalFree(split);
        }
        CHECK(same, "a folder for the full window survives:%ls", formatted ? formatted : L"");
        free(formatted);
    }

    printf("\nRight-click menu (in a private registry file)\n");
    GetTempPathW(MAX_PATH, folder);
    swprintf_s(hive, MAX_PATH, L"%sFindTest-%lu.hive", folder, GetCurrentProcessId());
    error = RegLoadAppKeyW(hive, &root, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0);
    if (error != ERROR_SUCCESS)
    {
        CHECK(FALSE, "private registry file could not be opened (error %ld)", error);
        return;
    }

    CHECK(!Shell_HasMenu(root), "not there at first");
    CHECK(Shell_RemoveMenu(root) == ERROR_SUCCESS, "removing what is not there succeeds");
    error = RegCreateKeyExW(root, L"Software\\Classes\\*\\shell\\SomeOtherApp", 0, NULL, 0,
                            KEY_ALL_ACCESS, NULL, &other, NULL);
    if (error == ERROR_SUCCESS)
        RegCloseKey(other);

    CHECK(Shell_AddMenu(root, L"C:\\My Apps\\Popup.exe") == ERROR_SUCCESS && Shell_HasMenu(root) &&
          Shell_HasFolderMenu(root), "added for files and folders");
    CheckValue(root, SHELL_MENU_KEY, NULL, SHELL_MENU_TEXT);
    CheckValue(root, SHELL_MENU_KEY, L"MultiSelectModel", L"Single");
    CheckValue(root, SHELL_MENU_KEY, L"Icon", L"\"C:\\My Apps\\Popup.exe\",0");
    CheckValue(root, SHELL_MENU_KEY L"\\command", NULL, L"\"C:\\My Apps\\Popup.exe\" --file \"%1\"");
    CheckValue(root, SHELL_FOLDER_MENU_KEY, NULL, SHELL_MENU_TEXT);
    CheckValue(root, SHELL_FOLDER_MENU_KEY L"\\command", NULL,
               L"\"C:\\My Apps\\Popup.exe\" --folder \"%1\"");
    CHECK(Shell_AddMenu(root, L"D:\\Moved\\Popup.exe") == ERROR_SUCCESS, "added again after moving");
    CheckValue(root, SHELL_MENU_KEY L"\\command", NULL, L"\"D:\\Moved\\Popup.exe\" --file \"%1\"");
    CheckValue(root, SHELL_FOLDER_MENU_KEY L"\\command", NULL, L"\"D:\\Moved\\Popup.exe\" --folder \"%1\"");
    CHECK(Shell_AddMenu(root, L"C:\\100%1\\Popup.exe") == ERROR_BAD_PATHNAME, "unsafe program path refused");

    CHECK(Shell_RemoveMenu(root) == ERROR_SUCCESS && !Shell_HasMenu(root) && !Shell_HasFolderMenu(root),
          "removed, for files and folders");
    error = RegOpenKeyExW(root, L"Software\\Classes\\*\\shell\\SomeOtherApp", 0, KEY_READ, &other);
    CHECK(error == ERROR_SUCCESS, "another app's entry is kept");
    if (error == ERROR_SUCCESS)
        RegCloseKey(other);
    CHECK(Shell_HasMenu(HKEY_CURRENT_USER) == hadMenu, "the real menu was not changed");

    /* The registry also creates log files next to it. */
    RegCloseKey(root);
    swprintf_s(pattern, MAX_PATH, L"%s*", hive);
    find = FindFirstFileW(pattern, &found);
    if (find != INVALID_HANDLE_VALUE)
    {
        do
        {
            WCHAR file[MAX_PATH * 2];
            swprintf_s(file, ARRAYSIZE(file), L"%s%s", folder, found.cFileName);
            SetFileAttributesW(file, FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(file);
        } while (FindNextFileW(find, &found));
        FindClose(find);
    }
}

static void RunTests(const WCHAR *tag, DWORD pid, const Shared *shared, HANDLE command,
                     HANDLE done, HANDLE childProcess)
{
    WCHAR text[MAX_PATH], upper[MAX_PATH], directory[MAX_PATH], longDirectory[MAX_PATH];
    FindSearch *search, *other;
    const FindResult *r;
    FindResult copy;
    WCHAR **types;
    size_t count, i;
    BOOL sorted = TRUE, hasFile = FALSE, allMatch = TRUE;
    DWORD before, after, error;
    HANDLE probe;

    printf("\nObject types\n");
    types = Find_GetTypes(&count);
    for (i = 0; i < count; i++)
    {
        if (i && _wcsicmp(types[i - 1], types[i]) > 0)
            sorted = FALSE;
        if (wcscmp(types[i], L"File") == 0)
            hasFile = TRUE;
    }
    CHECK(count > 20 && sorted && hasFile, "%zu types, sorted, including File", count);
    Find_FreeTypes(types, count);

    printf("\nSearch by name\n");
    search = Search(tag, NULL, FALSE);
    Expect(search, pid, FIND_HANDLE, shared->event, L"Event", L"-event");
    Expect(search, pid, FIND_HANDLE, shared->mutex, L"Mutant", L"-mutex");
    Expect(search, pid, FIND_HANDLE, shared->section, L"Section", L"-section");
    Expect(search, pid, FIND_HANDLE, shared->file, L"File", L"-File.txt");
    Expect(search, pid, FIND_MAPPED, shared->mappedFile, L"Mapped file", L"-Mapped.bin");

    GetTempPathW(MAX_PATH, directory);
    GetLongPathNameW(directory, longDirectory, MAX_PATH);
    swprintf_s(text, MAX_PATH, L"%s%s-File.txt", longDirectory, tag);
    swprintf_s(upper, MAX_PATH, L"%s%s-File.txt", directory, tag);
    r = Locate(search, pid, FIND_HANDLE, shared->file);
    /* Windows keeps the path a file was opened by, so a temporary folder with a
     * short (8.3) name, as on build servers, stays short. */
    CHECK(r && (_wcsicmp(r->name, text) == 0 || _wcsicmp(r->name, upper) == 0),
          "device path converted to exact DOS path");
    CHECK(r && wcsncmp(r->originalName, L"\\Device\\", 8) == 0, "native path is kept");
    CHECK(r && wcsstr(r->processName, L"engine_tests") && r->access && r->processCreateTime,
          "process name, access and creation time are set");

    r = Locate(search, pid, FIND_HANDLE, shared->protectedEvent);
    CHECK(r && (r->attributes & FIND_ATTR_PROTECT_CLOSE), "protected attribute");
    r = Locate(search, pid, FIND_HANDLE, shared->inheritEvent);
    CHECK(r && (r->attributes & FIND_ATTR_INHERIT), "inherit attribute");
    CHECK(!Locate(search, pid, FIND_HANDLE, shared->unnamedEvent), "unnamed objects are left out");
    Find_Free(search);

    printf("\nText matching\n");
    wcscpy_s(upper, MAX_PATH, tag);
    _wcsupr_s(upper, MAX_PATH);
    search = Search(upper, L"Event", FALSE);
    CHECK(Locate(search, pid, FIND_HANDLE, shared->event) != NULL, "case is ignored by default");
    Find_Free(search);
    search = Search(upper, L"Event", TRUE);
    CHECK(Find_Count(search) == 0, "match case: wrong case finds nothing");
    Find_Free(search);
    search = Search(tag, L"Event", TRUE);
    CHECK(Locate(search, pid, FIND_HANDLE, shared->event) != NULL, "match case: right case matches");
    Find_Free(search);
    search = Search(L"no-such-object-7f3a91c2", NULL, FALSE);
    CHECK(Find_Count(search) == 0, "no false positives");
    Find_Free(search);

    printf("\nType filter\n");
    search = Search(L"", L"Mutant", FALSE);
    for (i = 0; i < Find_Count(search); i++)
    {
        if (wcscmp(Find_Get(search, i)->typeName, L"Mutant") != 0)
            allMatch = FALSE;
    }
    CHECK(allMatch && Locate(search, pid, FIND_HANDLE, shared->mutex), "only the chosen type");
    Find_Free(search);
    search = Search(tag, L"File", FALSE);
    CHECK(Locate(search, pid, FIND_MAPPED, shared->mappedFile) != NULL,
          "File includes mapped files");
    Find_Free(search);

    printf("\nDLLs and mapped images\n");
    search = Search(L"winmm.dll", NULL, FALSE);
    Expect(search, pid, FIND_MODULE, shared->dll, L"DLL", L":\\");
    Find_Free(search);
    GetSystemDirectoryW(text, MAX_PATH);
    wcscat_s(text, MAX_PATH, L"\\winmm.dll");
    search = SearchExact(text);
    CHECK(Locate(search, pid, FIND_MODULE, shared->dll) != NULL, "DLL found by its exact path");
    Find_Free(search);
    search = Search(L"dbghelp.dll", NULL, FALSE);
    Expect(search, pid, FIND_MAPPED, shared->mappedImage, L"Mapped image", L":\\");
    Find_Free(search);
    search = Search(L"ntoskrnl.exe", NULL, FALSE);
    r = NULL;
    for (i = 0; i < Find_Count(search) && !r; i++)
    {
        if (Find_Get(search, i)->pid == 4 && Find_Get(search, i)->kind == FIND_MODULE)
            r = Find_Get(search, i);
    }
    CHECK(r && wcsstr(r->name, L":\\"), "kernel module -> %ls", r ? r->name : L"(not found)");
    Find_Free(search);

    printf("\nFriendly names, and a hung pipe\n");
    search = Search(L"", NULL, FALSE);
    Expect(search, pid, FIND_HANDLE, shared->key, L"Key", L"HKCU\\Environment");
    swprintf_s(text, MAX_PATH, L"(%lu)", pid);
    Expect(search, pid, FIND_HANDLE, shared->process, L"Process", text);
    swprintf_s(text, MAX_PATH, L"(%lu): unnamed thread (", pid);
    Expect(search, pid, FIND_HANDLE, shared->thread, L"Thread", text);
    Expect(search, pid, FIND_HANDLE, shared->token, L"Token", L"(Primary)");
    CHECK(!Locate(search, pid, FIND_HANDLE, shared->job), "unnamed job is left out");
    swprintf_s(text, MAX_PATH, L"TCP on 127.0.0.1:%u", shared->port);
    Expect(search, pid, FIND_HANDLE, shared->socket, L"File", text);
    CHECK(Find_TimeoutCount(search) >= 1, "hung pipe was skipped, and the search still finished");
    Find_Free(search);

    printf("\nSearch by value\n");
    swprintf_s(text, MAX_PATH, L"0x%llx", (ULONGLONG)shared->event);
    search = Search(text, L"Event", FALSE);
    CHECK(Locate(search, pid, FIND_HANDLE, shared->event) != NULL, "hexadecimal handle value");
    Find_Free(search);
    search = Search(text, L"Key", FALSE);
    CHECK(Locate(search, pid, FIND_HANDLE, shared->event) != NULL,
          "a handle value matches whatever the type filter is");
    Find_Free(search);
    swprintf_s(text, MAX_PATH, L"%llu", (ULONGLONG)shared->event);
    search = Search(text, L"Event", FALSE);
    CHECK(Locate(search, pid, FIND_HANDLE, shared->event) != NULL, "decimal handle value");
    Find_Free(search);
    swprintf_s(text, MAX_PATH, L"0o%llo", (ULONGLONG)shared->event);
    search = Search(text, L"Event", FALSE);
    CHECK(Locate(search, pid, FIND_HANDLE, shared->event) != NULL, "octal handle value");
    Find_Free(search);
    swprintf_s(text, MAX_PATH, L"0x%llx", (ULONGLONG)shared->unnamedEvent);
    search = Search(text, L"Event", FALSE);
    CHECK(!Locate(search, pid, FIND_HANDLE, shared->unnamedEvent),
          "an unnamed object is left out, even by value");
    Find_Free(search);
    swprintf_s(text, MAX_PATH, L"0x%llx", (ULONGLONG)shared->dll);
    search = Search(text, L"File", FALSE);
    CHECK(Locate(search, pid, FIND_MODULE, shared->dll) != NULL, "DLL base address");
    Find_Free(search);

    printf("\nClosing handles (in the child only)\n");
    search = Search(tag, NULL, FALSE);

    r = Locate(search, pid, FIND_HANDLE, shared->event);
    CHECK(r && !Find_IsCriticalProcess(r), "child is not a critical process");
    CHECK(r && EventExists(tag, L"event"), "event exists before");
    if (r)
    {
        copy = *r;
        copy.processCreateTime++;
        CHECK(Find_CloseHandle(&copy) == FIND_ERROR_STALE && EventExists(tag, L"event"),
              "refused when the PID belongs to another process");
        copy = *r;
        copy.originalName = L"\\Something\\Else";
        CHECK(Find_CloseHandle(&copy) == FIND_ERROR_STALE && EventExists(tag, L"event"),
              "refused when the object has another name");
        copy = *r;
        copy.typeName = L"Mutant";
        CHECK(Find_CloseHandle(&copy) == FIND_ERROR_STALE && EventExists(tag, L"event"),
              "refused when the object has another type");

        error = Find_CloseHandle(r);
        CHECK(error == ERROR_SUCCESS && !EventExists(tag, L"event"),
              "closed, and the event is gone (error %lu)", error);
        CHECK(Find_CloseHandle(r) != ERROR_SUCCESS, "closing it twice fails");
    }

    r = Locate(search, pid, FIND_HANDLE, shared->file);
    swprintf_s(text, MAX_PATH, L"%s%s-File.txt", longDirectory, tag);
    probe = CreateFileW(text, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, 0, NULL);
    CHECK(probe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION,
          "file is locked before");
    if (probe != INVALID_HANDLE_VALUE)
        CloseHandle(probe);
    error = r ? Find_CloseHandle(r) : ERROR_NOT_FOUND;
    CHECK(error == ERROR_SUCCESS && GetFileAttributesW(text) == INVALID_FILE_ATTRIBUTES,
          "closed, and the delete-on-close file is gone (error %lu)", error);

    r = Locate(search, pid, FIND_HANDLE, shared->protectedEvent);
    CHECK(r && Find_CloseHandle(r) == ERROR_ACCESS_DENIED && EventExists(tag, L"protected"),
          "protected handle is refused");
    r = Locate(search, pid, FIND_MAPPED, shared->mappedFile);
    CHECK(r && Find_CloseHandle(r) == ERROR_INVALID_PARAMETER, "mapped file is refused");

    r = Locate(search, pid, FIND_HANDLE, shared->staleEvent);
    CHECK(r && wcsstr(r->name, L"-stale"), "0x%llx found before its owner closes it -> %ls",
          (ULONGLONG)shared->staleEvent, r ? r->name : L"(not found)");
    SetEvent(command);
    CHECK(WaitForSingleObject(done, 10000) == WAIT_OBJECT_0 && !EventExists(tag, L"stale"),
          "owner closed it");
    error = r ? Find_CloseHandle(r) : ERROR_NOT_FOUND;
    CHECK(error == FIND_ERROR_STALE, "handle closed by its owner is stale (error %lu)", error);

    r = Locate(search, pid, FIND_HANDLE, shared->mutex);
    SetEvent(command);
    WaitForSingleObject(childProcess, 10000);
    error = r ? Find_CloseHandle(r) : ERROR_SUCCESS;
    CHECK(error != ERROR_SUCCESS, "handle in an exited process fails (error %lu)", error);
    Find_Free(search);

    printf("\nCancelling, overlapping searches and leaks\n");
    {
        FindOptions everything = { 0 };
        ULONGLONG start = GetTickCount64();

        search = Find_Start(&everything, NULL, 0);
        Sleep(50);
        Find_Free(search);
        CHECK(GetTickCount64() - start < 10000, "cancelled in %llu ms", GetTickCount64() - start);

        search = Find_Start(&everything, NULL, 0);
        other = Find_Start(&everything, NULL, 0);
        CHECK(search && other && Find_Wait(search, 90000) && Find_Wait(other, 90000) &&
              Find_Count(search) > 0 && Find_Count(other) > 0, "two searches at once");
        Find_Free(search);
        Find_Free(other);
    }

    Find_Free(Search(L"", NULL, FALSE));
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (i = 0; i < 5; i++)
        Find_Free(Search(L"", NULL, FALSE));
    GetProcessHandleCount(GetCurrentProcess(), &after);
    CHECK(after <= before + 10, "no handle leak over 5 full searches (%lu -> %lu)", before, after);
}

static void CheckAccess(const WCHAR *type, ULONG access, const WCHAR *expected)
{
    FindResult r = { FIND_HANDLE };
    WCHAR text[64];

    r.typeName = (WCHAR *)type;
    r.access = access;
    Describe_Access(&r, text, ARRAYSIZE(text));
    CHECK(wcscmp(text, expected) == 0, "%ls 0x%lx is \"%ls\"", type, access, text);
}

static void RunDescribeTests(void)
{
    FindResult r = { FIND_HANDLE };
    WCHAR text[64];
    FILETIME now;
    ULONGLONG time;

    printf("\nPlain-language descriptions\n");
    CheckAccess(L"File", FILE_GENERIC_READ, L"Read");
    CheckAccess(L"File", FILE_GENERIC_READ | FILE_GENERIC_WRITE, L"Read and write");
    CheckAccess(L"File", FILE_GENERIC_READ | FILE_GENERIC_WRITE | DELETE, L"Read, write and delete");
    CheckAccess(L"File", FILE_ALL_ACCESS, L"Full control");
    CheckAccess(L"File", FILE_READ_ATTRIBUTES | SYNCHRONIZE, L"Attributes only");
    CheckAccess(L"Key", KEY_READ, L"Read");
    CheckAccess(L"Key", KEY_ALL_ACCESS, L"Full control");
    CheckAccess(L"Process", PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, L"Read");
    CheckAccess(L"Process", PROCESS_TERMINATE, L"End");
    CheckAccess(L"Event", EVENT_ALL_ACCESS, L"Full control");
    CheckAccess(L"Event", SYNCHRONIZE, L"Wait only");

    r.typeName = L"File";
    r.access = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
    CHECK(Describe_Use(&r, FALSE) == USE_EDIT, "open for writing is editing");
    r.access = FILE_GENERIC_READ;
    CHECK(Describe_Use(&r, FALSE) == USE_READ, "open for reading is reading");
    CHECK(Describe_Use(&r, TRUE) == USE_FOLDER, "inside a searched folder");
    r.kind = FIND_MODULE;
    r.typeName = L"DLL";
    CHECK(Describe_Use(&r, FALSE) == USE_PROGRAM, "a DLL is part of a program");
    Describe_Access(&r, text, ARRAYSIZE(text));
    CHECK(!text[0], "a DLL has no access to describe");

    GetSystemTimeAsFileTime(&now);
    time = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
    Describe_Time(time, text, ARRAYSIZE(text));
    CHECK(wcsncmp(text, L"Today ", 6) == 0, "now is \"%ls\"", text);
    Describe_Time(time - 3ULL * 86400 * 10000000, text, ARRAYSIZE(text));
    CHECK(wcsncmp(text, L"Today", 5) != 0 && wcsncmp(text, L"Yesterday", 9) != 0 && text[0],
          "three days ago is \"%ls\"", text);
    Describe_ShortName(L"WINWORD.EXE", text, ARRAYSIZE(text));
    CHECK(wcscmp(text, L"WINWORD") == 0, "short name without .exe");
}

int wmain(int argc, WCHAR **argv)
{
    WCHAR tag[64], name[MAX_PATH], path[MAX_PATH], commandLine[MAX_PATH * 2];
    HANDLE mapping, ready, command, done, waits[2];
    Shared *shared;
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION child;

    if (argc == 3 && wcscmp(argv[1], L"--child") == 0)
        return RunChild(argv[2]);
    if (argc >= 4 && wcscmp(argv[1], L"--helper") == 0)
        return RunHelper(argc, argv);

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("SeDebugPrivilege: %s\n", Find_EnableDebugPrivilege() ? "enabled" : "not available");

    swprintf_s(tag, ARRAYSIZE(tag), L"FindTest-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    swprintf_s(name, MAX_PATH, L"Local\\%s-shared", tag);
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Shared), name);
    shared = mapping ? MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0) : NULL;
    if (shared)
        shared->parentPid = GetCurrentProcessId();
    ready = CreateNamedEvent(tag, L"ready");
    command = CreateNamedEvent(tag, L"command");
    done = CreateNamedEvent(tag, L"done");

    GetModuleFileNameW(NULL, path, MAX_PATH);
    swprintf_s(commandLine, ARRAYSIZE(commandLine), L"\"%s\" --child %s", path, tag);

    if (!shared || !ready || !command || !done ||
        !CreateProcessW(path, commandLine, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &child))
    {
        printf("setup failed (error %lu)\n", GetLastError());
        return 1;
    }

    waits[0] = ready;
    waits[1] = child.hProcess;
    if (WaitForMultipleObjects(2, waits, FALSE, 30000) != WAIT_OBJECT_0 ||
        shared->magic != SHARED_MAGIC)
    {
        printf("child did not start\n");
        TerminateProcess(child.hProcess, 1);
        return 1;
    }

    RunTests(tag, child.dwProcessId, shared, command, done, child.hProcess);

    if (WaitForSingleObject(child.hProcess, 0) != WAIT_OBJECT_0)
        TerminateProcess(child.hProcess, 1);

    RunShellTests();
    RunDescribeTests();
    RunExitTests();
    RunFileTests();

    printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
