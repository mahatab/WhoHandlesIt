/*
 * Find Handles or DLLs - search engine.
 *
 * Derived from System Informer. Copyright (c) 2022 Winsider Seminars &
 * Solutions, Inc. MIT license, see LICENSE.txt.
 *
 * How it works:
 *   1. Snapshot every handle on the system, then every process.
 *   2. A small thread pool duplicates each handle into this process and asks
 *      the kernel for its name.
 *   3. The pool then walks each process' address space for DLLs, mapped images
 *      and mapped files.
 */
#include "engine.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <ip2string.h>
#include <afunix.h>
#include <ws2bth.h>
#include <initguid.h>
#include <hvsocket.h>
#include <winternl.h>
#include <psapi.h>
#include <sddl.h>
#include <process.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* Native API definitions that the SDK does not provide                      */
/* ------------------------------------------------------------------------ */

#define ST_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#define ST_BUFFER_OVERFLOW      ((NTSTATUS)0x80000005L)
#define ST_BUFFER_TOO_SMALL     ((NTSTATUS)0xC0000023L)
#define ST_PENDING              ((NTSTATUS)0x00000103L)
#define ST_UNSUCCESSFUL         ((NTSTATUS)0xC0000001L)

#define CLASS_SystemProcessInformation        5
#define CLASS_SystemModuleInformation         11
#define CLASS_SystemExtendedHandleInformation 64
#define CLASS_ObjectNameInformation           1
#define CLASS_ObjectTypeInformation           2
#define CLASS_ObjectTypesInformation          3
#define CLASS_SectionBasicInformation         0
#define CLASS_SystemProcessIdInformation      88
#define CLASS_ThreadIsTerminated              20
#define CLASS_ThreadNameInformation           38

typedef struct HANDLE_ENTRY
{
    PVOID     Object;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR HandleValue;
    ULONG     GrantedAccess;
    USHORT    CreatorBackTraceIndex;
    USHORT    ObjectTypeIndex;
    ULONG     HandleAttributes;
    ULONG     Reserved;
} HANDLE_ENTRY;

typedef struct HANDLE_SNAPSHOT
{
    ULONG_PTR    NumberOfHandles;
    ULONG_PTR    Reserved;
    HANDLE_ENTRY Handles[1];
} HANDLE_SNAPSHOT;

typedef struct PROCESS_ENTRY
{
    ULONG          NextEntryOffset;
    ULONG          NumberOfThreads;
    LARGE_INTEGER  WorkingSetPrivateSize;
    ULONG          HardFaultCount;
    ULONG          NumberOfThreadsHighWatermark;
    ULONGLONG      CycleTime;
    LARGE_INTEGER  CreateTime;
    LARGE_INTEGER  UserTime;
    LARGE_INTEGER  KernelTime;
    UNICODE_STRING ImageName;
    LONG           BasePriority;
    HANDLE         UniqueProcessId;
} PROCESS_ENTRY;

typedef struct OBJECT_TYPE_ENTRY
{
    UNICODE_STRING  TypeName;
    ULONG           Counters[12];
    ULONG           InvalidAttributes;
    GENERIC_MAPPING GenericMapping;
    ULONG           ValidAccessMask;
    BOOLEAN         SecurityRequired;
    BOOLEAN         MaintainHandleCount;
    UCHAR           TypeIndex;
    CHAR            ReservedByte;
    ULONG           PoolType;
    ULONG           DefaultPagedPoolCharge;
    ULONG           DefaultNonPagedPoolCharge;
} OBJECT_TYPE_ENTRY;

typedef struct KERNEL_MODULE
{
    HANDLE Section;
    PVOID  MappedBase;
    PVOID  ImageBase;
    ULONG  ImageSize;
    ULONG  Flags;
    USHORT LoadOrderIndex;
    USHORT InitOrderIndex;
    USHORT LoadCount;
    USHORT OffsetToFileName;
    UCHAR  FullPathName[256];
} KERNEL_MODULE;

typedef struct KERNEL_MODULES
{
    ULONG         NumberOfModules;
    KERNEL_MODULE Modules[1];
} KERNEL_MODULES;

typedef struct SECTION_BASIC
{
    PVOID         BaseAddress;
    ULONG         AllocationAttributes;
    LARGE_INTEGER MaximumSize;
} SECTION_BASIC;

typedef struct PROCESS_ID_INFO
{
    HANDLE         ProcessId;
    UNICODE_STRING ImageName;
} PROCESS_ID_INFO;

/* Guard the hand-written layouts against typos. */
C_ASSERT(sizeof(PROCESS_ID_INFO) == 24);
C_ASSERT(sizeof(HANDLE_ENTRY) == 40);
C_ASSERT(FIELD_OFFSET(PROCESS_ENTRY, CreateTime) == 32);
C_ASSERT(FIELD_OFFSET(PROCESS_ENTRY, UniqueProcessId) == 80);
C_ASSERT(sizeof(OBJECT_TYPE_ENTRY) == 104);
C_ASSERT(sizeof(KERNEL_MODULE) == 296);

NTSYSAPI NTSTATUS NTAPI NtQuerySection(HANDLE Section, int Class, PVOID Buffer,
                                       SIZE_T Length, PSIZE_T ReturnLength);

NTSYSAPI NTSTATUS NTAPI NtMapViewOfSection(HANDLE Section, HANDLE Process, PVOID *Base,
                                           ULONG_PTR ZeroBits, SIZE_T CommitSize,
                                           PLARGE_INTEGER Offset, PSIZE_T ViewSize,
                                           int Inherit, ULONG AllocationType, ULONG Protect);
NTSYSAPI NTSTATUS NTAPI NtOpenProcess(PHANDLE Process, ACCESS_MASK Access,
                                      POBJECT_ATTRIBUTES Attributes, CLIENT_ID *Id);
NTSYSAPI NTSTATUS NTAPI NtOpenThread(PHANDLE Thread, ACCESS_MASK Access,
                                     POBJECT_ATTRIBUTES Attributes, CLIENT_ID *Id);

/* AFD (Winsock kernel driver) requests. */
#define IOCTL_AFD_GET_ADDRESS        0x1202F
#define IOCTL_AFD_GET_REMOTE_ADDRESS 0x1203F
#define IOCTL_AFD_GET_CONTEXT        0x12043
#define AFD_SHARED_INFO_SIZE         120 /* sizeof(SOCK_SHARED_INFO) */

#define MAX_TYPES        256
/* Not based on the CPU count: when it matters, these threads are waiting for
 * hung handles to time out. 160 of those take 20 s with 8 threads, 3 s with 64. */
#define POOL_THREADS     64
#define QUERY_TIMEOUT_MS 1000
#define MAX_SNAPSHOT     (512u * 1024 * 1024)
#define MAX_NATIVE_PATH  32768
#define MAX_NETWORKS     16

#define IOCTL_QUERY_MOUNT_POINTS 0x6D0008 /* IOCTL_MOUNTMGR_QUERY_POINTS */

typedef struct MOUNT_ENTRY
{
    ULONG  LinkOffset;
    USHORT LinkLength;
    ULONG  IdOffset;
    USHORT IdLength;
    ULONG  DeviceOffset;
    USHORT DeviceLength;
} MOUNT_ENTRY;

typedef struct MOUNT_ENTRIES
{
    ULONG       Size;
    ULONG       Count;
    MOUNT_ENTRY Entries[1];
} MOUNT_ENTRIES;

C_ASSERT(sizeof(MOUNT_ENTRY) == 24);

/* ------------------------------------------------------------------------ */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------ */

static WCHAR *DupStringN(const WCHAR *text, size_t length)
{
    WCHAR *copy = malloc((length + 1) * sizeof(WCHAR));

    if (copy)
    {
        if (length)
            memcpy(copy, text, length * sizeof(WCHAR));
        copy[length] = 0;
    }
    return copy;
}

static WCHAR *DupString(const WCHAR *text)
{
    return DupStringN(text, wcslen(text));
}

static WCHAR *DupUnicodeString(const UNICODE_STRING *text)
{
    return DupStringN(text->Buffer, text->Buffer ? text->Length / sizeof(WCHAR) : 0);
}

static WCHAR *FormatString(const WCHAR *format, ...)
{
    va_list args;
    int length;
    WCHAR *text = NULL;

    va_start(args, format);
    length = _vscwprintf(format, args);
    va_end(args);

    if (length >= 0 && (text = malloc(((size_t)length + 1) * sizeof(WCHAR))) != NULL)
    {
        va_start(args, format);
        _vsnwprintf_s(text, (size_t)length + 1, _TRUNCATE, format, args);
        va_end(args);
    }
    return text;
}

/* If text starts with prefix, followed by a separator or the end of the
 * string, returns the remainder. The boundary check stops HarddiskVolume1
 * from matching HarddiskVolume10. */
static const WCHAR *SkipPathPrefix(const WCHAR *text, const WCHAR *prefix)
{
    size_t length = wcslen(prefix);

    if (length && _wcsnicmp(text, prefix, length) == 0 &&
        (text[length] == L'\\' || text[length] == 0))
        return text + length;
    return NULL;
}

/* Grows the buffer until the information fits. Free the result with free(). */
static NTSTATUS QuerySystem(int infoClass, void **buffer)
{
    ULONG size = 0x40000;

    *buffer = NULL;

    for (;;)
    {
        ULONG needed = 0;
        NTSTATUS status;
        void *data = malloc(size);

        if (!data)
            return (NTSTATUS)0xC0000017L; /* STATUS_NO_MEMORY */

        status = NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)infoClass, data, size, &needed);

        if (NT_SUCCESS(status))
        {
            *buffer = data;
            return status;
        }

        free(data);

        if (status != ST_INFO_LENGTH_MISMATCH)
            return status;
        if (size >= MAX_SNAPSHOT)
            return (NTSTATUS)0xC000009AL; /* STATUS_INSUFFICIENT_RESOURCES */

        /* Leave headroom: the system keeps changing between calls. */
        if (needed > size && needed < MAX_SNAPSHOT / 2)
            size = needed + needed / 8;
        else
            size = min(size * 2, MAX_SNAPSHOT);
    }
}

/* ------------------------------------------------------------------------ */
/* Object types                                                              */
/* ------------------------------------------------------------------------ */

/* Fills names[TypeIndex]; entries are heap strings, or NULL if unused. */
static BOOL LoadTypes(WCHAR *names[MAX_TYPES])
{
    ULONG size = 0x8000;
    BYTE *buffer;
    NTSTATUS status;
    ULONG count, i;
    OBJECT_TYPE_ENTRY *type;

    for (;;)
    {
        if ((buffer = malloc(size)) == NULL)
            return FALSE;

        status = NtQueryObject(NULL, (OBJECT_INFORMATION_CLASS)CLASS_ObjectTypesInformation,
                               buffer, size, NULL);
        if (status != ST_INFO_LENGTH_MISMATCH || size > 0x1000000)
            break;

        free(buffer);
        size *= 2;
    }

    if (!NT_SUCCESS(status))
    {
        free(buffer);
        return FALSE;
    }

    count = *(ULONG *)buffer;
    type = (OBJECT_TYPE_ENTRY *)(buffer + sizeof(ULONG_PTR));

    for (i = 0; i < count; i++)
    {
        if (!names[type->TypeIndex])
            names[type->TypeIndex] = DupUnicodeString(&type->TypeName);

        type = (OBJECT_TYPE_ENTRY *)((BYTE *)(type + 1) +
            (((size_t)type->TypeName.MaximumLength + sizeof(ULONG_PTR) - 1) &
             ~(sizeof(ULONG_PTR) - 1)));
    }

    free(buffer);
    return TRUE;
}

static int __cdecl CompareStringPointers(const void *a, const void *b)
{
    return _wcsicmp(*(WCHAR *const *)a, *(WCHAR *const *)b);
}

WCHAR **Find_GetTypes(size_t *count)
{
    WCHAR **names = calloc(MAX_TYPES, sizeof(WCHAR *));
    size_t i, n = 0;

    *count = 0;
    if (!names)
        return NULL;

    if (!LoadTypes(names))
    {
        free(names);
        return NULL;
    }

    for (i = 0; i < MAX_TYPES; i++)
    {
        if (names[i])
        {
            WCHAR *name = names[i];
            names[i] = NULL;
            names[n++] = name;
        }
    }

    qsort(names, n, sizeof(WCHAR *), CompareStringPointers);
    *count = n;
    return names;
}

void Find_FreeTypes(WCHAR **types, size_t count)
{
    size_t i;

    if (types)
    {
        for (i = 0; i < count; i++)
            free(types[i]);
        free(types);
    }
}

/* ------------------------------------------------------------------------ */
/* Queries with a timeout                                                    */
/*                                                                           */
/* Asking for the name of a file object can block forever: for a synchronous */
/* file the kernel waits for the file lock, which is held for as long as     */
/* another thread is blocked in e.g. ReadFile on a pipe. No timeout can be   */
/* given, so these queries run on a thread that can be thrown away.          */
/*                                                                           */
/* That thread must only make system calls. TerminateThread while it held    */
/* the heap or loader lock would deadlock the whole process, so it is never  */
/* terminated before it has finished starting.                               */
/* ------------------------------------------------------------------------ */

typedef enum QueryOp
{
    OP_EXIT,
    OP_NAME,
    OP_SOCKET
} QueryOp;

typedef enum QueryOutcome
{
    QUERY_DONE,
    QUERY_TIMED_OUT, /* thread terminated; the target handle can be closed */
    QUERY_STUCK      /* thread would not die; the target must be leaked */
} QueryOutcome;

typedef struct SocketInfo
{
    BOOL hasShared, hasLocal, hasRemote;
    union
    {
        LONG values[4]; /* state, address family, socket type, protocol */
        BYTE raw[1024];
    } shared;
    SOCKADDR_STORAGE local, remote;
    BYTE padding[128]; /* TDI transports return more than a SOCKADDR */
} SocketInfo;

/* Everything the thread touches lives here, so that it can be abandoned. */
typedef struct QueryWorker
{
    HANDLE   thread, startEvent, doneEvent, ioEvent;
    QueryOp  op;
    HANDLE   target;
    NTSTATUS status;
    SocketInfo socket;
    union
    {
        UNICODE_STRING name;
        /* A UNICODE_STRING cannot exceed 64K, so this never has to grow. */
        BYTE raw[0x10000 + 64];
    } u;
} QueryWorker;

static NTSTATUS AfdQuery(QueryWorker *w, ULONG code, void *output, ULONG size, ULONG_PTR *returned)
{
    IO_STATUS_BLOCK iosb = { 0 };
    NTSTATUS status;

    /* Wait on an event, not the socket: it may not grant SYNCHRONIZE. With no
     * APC context, nothing is queued to the owner's completion port. */
    status = NtDeviceIoControlFile(w->target, w->ioEvent, NULL, NULL, &iosb, code,
                                   NULL, 0, output, size);
    if (status == ST_PENDING)
    {
        WaitForSingleObject(w->ioEvent, INFINITE);
        status = iosb.Status;
    }
    if (returned)
        *returned = iosb.Information;
    return status;
}

static void QuerySocket(QueryWorker *w)
{
    SocketInfo *s = &w->socket;
    ULONG_PTR returned;
    NTSTATUS status;

    status = AfdQuery(w, IOCTL_AFD_GET_CONTEXT, s->shared.raw, sizeof(s->shared.raw), &returned);
    s->hasShared = status == ST_BUFFER_OVERFLOW ||
                   (NT_SUCCESS(status) && returned >= AFD_SHARED_INFO_SIZE);

    s->hasLocal = NT_SUCCESS(AfdQuery(w, IOCTL_AFD_GET_ADDRESS, &s->local, sizeof(s->local), NULL));

    /* With no peer this can "succeed" without writing anything. A zero-sized
     * query only succeeds in that case. */
    if (!NT_SUCCESS(AfdQuery(w, IOCTL_AFD_GET_REMOTE_ADDRESS, NULL, 0, NULL)))
    {
        s->hasRemote = NT_SUCCESS(AfdQuery(w, IOCTL_AFD_GET_REMOTE_ADDRESS,
                                           &s->remote, sizeof(s->remote), NULL));
    }
}

static DWORD WINAPI QueryThread(void *parameter)
{
    QueryWorker *w = parameter;

    /* Started: Windows has run the thread's start-up, which holds the loader lock. */
    SetEvent(w->doneEvent);

    for (;;)
    {
        WaitForSingleObject(w->startEvent, INFINITE);

        switch (w->op)
        {
        case OP_NAME:
            w->status = NtQueryObject(w->target,
                                      (OBJECT_INFORMATION_CLASS)CLASS_ObjectNameInformation,
                                      w->u.raw, sizeof(w->u.raw), NULL);
            break;
        case OP_SOCKET:
            QuerySocket(w);
            w->status = 0;
            break;
        default:
            return 0;
        }

        SetEvent(w->doneEvent);
    }
}

static void FreeWorker(QueryWorker *w)
{
    if (!w)
        return;

    if (w->thread)
    {
        w->op = OP_EXIT;
        SetEvent(w->startEvent);
        WaitForSingleObject(w->thread, INFINITE);
        CloseHandle(w->thread);
    }
    if (w->startEvent) CloseHandle(w->startEvent);
    if (w->doneEvent)  CloseHandle(w->doneEvent);
    if (w->ioEvent)    CloseHandle(w->ioEvent);
    free(w);
}

static QueryWorker *CreateWorker(void)
{
    QueryWorker *w = calloc(1, sizeof(*w));

    if (!w)
        return NULL;

    w->startEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    w->doneEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    w->ioEvent = CreateEventW(NULL, FALSE, FALSE, NULL);

    if (!w->startEvent || !w->doneEvent || !w->ioEvent)
    {
        FreeWorker(w);
        return NULL;
    }
    return w;
}

/* *slot is created on demand, and replaced if its thread cannot be killed. */
static QueryOutcome RunQuery(QueryWorker **slot, QueryOp op, HANDLE target)
{
    QueryWorker *w = *slot;

    if (!w && (w = *slot = CreateWorker()) == NULL)
        return QUERY_TIMED_OUT;

    if (!w->thread)
    {
        /* The previous thread may have signalled just before it was killed. */
        ResetEvent(w->startEvent);
        ResetEvent(w->doneEvent);
        ResetEvent(w->ioEvent);

        w->thread = CreateThread(NULL, 64 * 1024, QueryThread, w,
                                 STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!w->thread)
            return QUERY_TIMED_OUT;

        /* Never terminate it before it has started: until then it may hold the
         * loader lock, and every thread that starts or exits later would hang.
         * On a busy machine start-up can take longer than QUERY_TIMEOUT_MS. */
        {
            HANDLE started[2] = { w->doneEvent, w->thread };

            if (WaitForMultipleObjects(2, started, FALSE, INFINITE) != WAIT_OBJECT_0)
            {
                CloseHandle(w->thread);
                w->thread = NULL;
                return QUERY_TIMED_OUT;
            }
        }
    }

    w->op = op;
    w->target = target;
    w->status = ST_UNSUCCESSFUL;
    if (op == OP_SOCKET)
        memset(&w->socket, 0, sizeof(w->socket));

    SetEvent(w->startEvent);
    if (WaitForSingleObject(w->doneEvent, QUERY_TIMEOUT_MS) == WAIT_OBJECT_0)
        return QUERY_DONE;

#pragma warning(suppress: 6258) /* see the comment above */
    TerminateThread(w->thread, 1);

    if (WaitForSingleObject(w->thread, QUERY_TIMEOUT_MS) == WAIT_OBJECT_0)
    {
        CloseHandle(w->thread);
        w->thread = NULL;
        return QUERY_TIMED_OUT;
    }

    /* Stuck in a driver that ignores termination. The kernel may still write
     * to the buffers, so leak them rather than corrupt the heap. */
    *slot = NULL;
    return QUERY_STUCK;
}

/* ------------------------------------------------------------------------ */
/* Search state                                                              */
/* ------------------------------------------------------------------------ */

typedef struct ProcessInfo
{
    DWORD     pid;
    ULONGLONG createTime;
    HANDLE    dupHandle; /* PROCESS_DUP_HANDLE, or NULL if access was denied */
    WCHAR    *name;
} ProcessInfo;

typedef struct MountPoint
{
    WCHAR *device; /* \Device\HarddiskVolume1 */
    WCHAR *link;   /* \\?\Volume{...} */
} MountPoint;

typedef struct SidName
{
    struct SidName *next;
    WCHAR *name;
    BYTE   sid[SECURITY_MAX_SID_SIZE];
} SidName;

struct FindSearch
{
    /* Parameters */
    WCHAR    *text;
    int       textLength;
    WCHAR    *type;
    WCHAR    *path; /* exact file search, or NULL */
    BOOL      folder; /* path is a folder: also match everything inside it */
    BOOL      matchCase;
    BOOL      hasNumber;
    ULONGLONG number;
    HWND      notify;
    UINT      message;

    /* Read-only while the pool is running */
    WCHAR           *types[MAX_TYPES];
    HANDLE_SNAPSHOT *handles;
    ProcessInfo     *processes;
    size_t           processCount;
    WCHAR            devices[26][MAX_PATH]; /* devices[0] is the target of A: */
    WCHAR            networks[MAX_NETWORKS][MAX_PATH]; /* \Device\Mup, ... */
    int              networkCount;
    MountPoint      *mounts;
    int              mountCount;
    WCHAR            windowsDirectory[MAX_PATH];
    WCHAR           *pathNames[4];   /* equivalent names of path */
    int              pathNameCount;
    WCHAR           *userKey;        /* \REGISTRY\USER\<sid> */
    WCHAR           *userClassesKey; /* \REGISTRY\USER\<sid>_Classes */

    /* Shared */
    HANDLE          thread;
    volatile LONG   cancel;
    volatile LONG64 nextHandle;
    volatile LONG64 nextProcess;
    volatile LONG   timeouts;
    DWORD           error;

    CRITICAL_SECTION lock; /* guards results and sidNames */
    FindResult **results;
    size_t       count, capacity;
    SidName     *sidNames;
};

static int __cdecl CompareProcesses(const void *a, const void *b)
{
    DWORD x = ((const ProcessInfo *)a)->pid;
    DWORD y = ((const ProcessInfo *)b)->pid;

    return (x > y) - (x < y);
}

static ProcessInfo *FindProcess(FindSearch *s, ULONG_PTR pid)
{
    ProcessInfo key = { 0 };

    if (!s->processes || pid > MAXDWORD)
        return NULL;

    key.pid = (DWORD)pid;
    return bsearch(&key, s->processes, s->processCount, sizeof(key), CompareProcesses);
}

static BOOL LoadProcesses(FindSearch *s)
{
    void *buffer;
    BYTE *cursor;
    size_t count = 1;
    NTSTATUS status = QuerySystem(CLASS_SystemProcessInformation, &buffer);

    if (!NT_SUCCESS(status))
    {
        s->error = RtlNtStatusToDosError(status);
        return FALSE;
    }

    for (cursor = buffer; ((PROCESS_ENTRY *)cursor)->NextEntryOffset; count++)
        cursor += ((PROCESS_ENTRY *)cursor)->NextEntryOffset;

    if ((s->processes = calloc(count, sizeof(*s->processes))) == NULL)
    {
        free(buffer);
        s->error = ERROR_NOT_ENOUGH_MEMORY;
        return FALSE;
    }

    for (cursor = buffer;;)
    {
        PROCESS_ENTRY *entry = (PROCESS_ENTRY *)cursor;
        ProcessInfo *p = &s->processes[s->processCount++];

        p->pid = (DWORD)(ULONG_PTR)entry->UniqueProcessId;
        p->createTime = (ULONGLONG)entry->CreateTime.QuadPart;
        p->name = p->pid == 0 ? DupString(L"System Idle Process")
                              : DupUnicodeString(&entry->ImageName);

        if (p->pid != 0)
            p->dupHandle = OpenProcess(PROCESS_DUP_HANDLE, FALSE, p->pid);

        if (!entry->NextEntryOffset)
            break;
        cursor += entry->NextEntryOffset;
    }

    free(buffer);
    qsort(s->processes, s->processCount, sizeof(*s->processes), CompareProcesses);
    return TRUE;
}

/* \Device\Mup, then the device of each network provider */
static void LoadNetworks(FindSearch *s)
{
    WCHAR order[1024], key[512];
    WCHAR *name, *next = NULL;
    DWORD size = sizeof(order);

    wcscpy_s(s->networks[s->networkCount++], MAX_PATH, L"\\Device\\Mup");

    if (RegGetValueW(HKEY_LOCAL_MACHINE,
                     L"System\\CurrentControlSet\\Control\\NetworkProvider\\Order",
                     L"ProviderOrder", RRF_RT_REG_SZ, NULL, order, &size) != ERROR_SUCCESS)
        return;

    for (name = wcstok_s(order, L",", &next); name && s->networkCount < MAX_NETWORKS;
         name = wcstok_s(NULL, L",", &next))
    {
        size = sizeof(s->networks[0]);
        if (_snwprintf_s(key, ARRAYSIZE(key), _TRUNCATE,
                         L"System\\CurrentControlSet\\Services\\%s\\NetworkProvider", name) > 0 &&
            RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DeviceName", RRF_RT_REG_SZ, NULL,
                         s->networks[s->networkCount], &size) == ERROR_SUCCESS)
            s->networkCount++;
    }
}

static BOOL IsInside(ULONG offset, ULONG length, ULONG size)
{
    return offset <= size && length <= size - offset;
}

static void LoadMounts(FindSearch *s)
{
    HANDLE manager = CreateFileW(L"\\\\.\\MountPointManager", FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    MOUNT_ENTRY all = { 0 };
    MOUNT_ENTRIES *points = NULL;
    DWORD size, returned = 0;
    ULONG i;

    if (manager == INVALID_HANDLE_VALUE)
        return;

    for (size = 0x4000; size <= 0x400000; size *= 4)
    {
        if ((points = malloc(size)) == NULL)
            break;
        if (DeviceIoControl(manager, IOCTL_QUERY_MOUNT_POINTS, &all, sizeof(all),
                            points, size, &returned, NULL))
            break;

        free(points);
        points = NULL;
        if (GetLastError() != ERROR_MORE_DATA)
            break;
    }
    CloseHandle(manager);

    if (points && returned >= (DWORD)FIELD_OFFSET(MOUNT_ENTRIES, Entries) &&
        points->Count <= (returned - (DWORD)FIELD_OFFSET(MOUNT_ENTRIES, Entries)) / sizeof(MOUNT_ENTRY) &&
        (s->mounts = calloc((size_t)points->Count + 1, sizeof(*s->mounts))) != NULL)
    {
        for (i = 0; i < points->Count; i++)
        {
            const MOUNT_ENTRY *entry = &points->Entries[i];
            MountPoint *mount = &s->mounts[s->mountCount];

            if (!entry->DeviceLength ||
                !IsInside(entry->LinkOffset, entry->LinkLength, returned) ||
                !IsInside(entry->DeviceOffset, entry->DeviceLength, returned))
                continue;

            mount->device = DupStringN((WCHAR *)((BYTE *)points + entry->DeviceOffset),
                                       entry->DeviceLength / sizeof(WCHAR));
            mount->link = DupStringN((WCHAR *)((BYTE *)points + entry->LinkOffset),
                                     entry->LinkLength / sizeof(WCHAR));
            if (!mount->device || !mount->link)
            {
                free(mount->device);
                free(mount->link);
                break;
            }

            /* \??\Volume{...} -> \\?\Volume{...} */
            if (wcsncmp(mount->link, L"\\??\\", 4) == 0)
                mount->link[1] = L'\\';
            s->mountCount++;
        }
    }
    free(points);
}

static void LoadPathPrefixes(FindSearch *s)
{
    WCHAR drive[3] = L"A:";
    WCHAR target[1024];
    HANDLE token;
    int i;

    for (i = 0; i < 26; i++)
    {
        drive[0] = (WCHAR)(L'A' + i);
        if (QueryDosDeviceW(drive, target, ARRAYSIZE(target)) && wcslen(target) < MAX_PATH)
            wcscpy_s(s->devices[i], MAX_PATH, target);
    }

    if (!GetSystemWindowsDirectoryW(s->windowsDirectory, MAX_PATH))
        s->windowsDirectory[0] = 0;

    LoadNetworks(s);
    LoadMounts(s);

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    {
        union { TOKEN_USER user; BYTE raw[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } info;
        DWORD size;
        WCHAR *sid;

        if (GetTokenInformation(token, TokenUser, &info, sizeof(info), &size) &&
            ConvertSidToStringSidW(info.user.User.Sid, &sid))
        {
            s->userKey = FormatString(L"\\REGISTRY\\USER\\%s", sid);
            s->userClassesKey = FormatString(L"\\REGISTRY\\USER\\%s_Classes", sid);
            LocalFree(sid);
        }
        CloseHandle(token);
    }
}

/* ------------------------------------------------------------------------ */
/* Friendly names                                                            */
/*                                                                           */
/* These follow System Informer's rules, so that both give the same results  */
/* when neither has a kernel driver. Where an exact file search does more,   */
/* the code says so: System Informer has no equivalent.                      */
/* ------------------------------------------------------------------------ */

/* \Device\HarddiskVolume3\x -> C:\x. Returns NULL if nothing matches. */
static WCHAR *ResolveDevice(FindSearch *s, const WCHAR *native)
{
    const WCHAR *rest;
    int i;

    for (i = 0; i < 26; i++)
    {
        if ((rest = SkipPathPrefix(native, s->devices[i])) != NULL)
            return FormatString(L"%c:%s", L'A' + i, rest);
    }

    for (i = 0; i < s->networkCount; i++)
    {
        if ((rest = SkipPathPrefix(native, s->networks[i])) == NULL || !rest[0])
            continue;

        /* Exact file search only. Mapped drives have extra parts:
         * \;LanmanRedirector\;Z:<session>\server\share\file */
        while (s->path && rest[0] == L'\\' && rest[1] == L';')
        {
            const WCHAR *next = wcschr(rest + 1, L'\\');
            if (!next)
                break;
            rest = next;
        }
        return FormatString(L"\\%s", rest);
    }

    /* Volumes without a drive letter */
    for (i = 0; i < s->mountCount; i++)
    {
        if ((rest = SkipPathPrefix(native, s->mounts[i].device)) != NULL)
            return FormatString(L"%s%s", s->mounts[i].link, rest);
    }
    return NULL;
}

static WCHAR *FriendlyPath(FindSearch *s, const WCHAR *native)
{
    WCHAR *path = ResolveDevice(s, native);

    return path ? path : DupString(native);
}

/* Modules, and drivers in particular, can have other kinds of paths. */
static WCHAR *FriendlyModulePath(FindSearch *s, const WCHAR *native)
{
    WCHAR *path;

    if (wcsncmp(native, L"\\??\\", 4) == 0)
        return DupString(native + 4);

    if (s->windowsDirectory[0])
    {
        if (_wcsnicmp(native, L"\\SystemRoot", 11) == 0)
            return FormatString(L"%s%s", s->windowsDirectory, native + 11);
        if (_wcsnicmp(native, L"System32\\", 9) == 0 || _wcsnicmp(native, L"SysWOW64\\", 9) == 0)
            return FormatString(L"%s\\%s", s->windowsDirectory, native);

        if ((path = ResolveDevice(s, native)) != NULL)
            return path;
        if (_wcsnicmp(native, L"\\Windows", 8) == 0)
            return FormatString(L"%c:%s", s->windowsDirectory[0], native);
    }
    return FriendlyPath(s, native);
}

/* \REGISTRY\MACHINE\x -> HKLM\x. Most specific prefixes first. */
static WCHAR *FriendlyKey(FindSearch *s, const WCHAR *native)
{
    const struct { const WCHAR *prefix, *name; } map[] =
    {
        { L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes", L"HKCR" },
        { L"\\REGISTRY\\MACHINE", L"HKLM" },
        { s->userClassesKey, L"HKCU\\Software\\Classes" },
        { s->userKey, L"HKCU" },
        { L"\\REGISTRY\\USER", L"HKU" },
    };
    const WCHAR *rest;
    size_t i;

    for (i = 0; i < ARRAYSIZE(map); i++)
    {
        if (map[i].prefix && (rest = SkipPathPrefix(native, map[i].prefix)) != NULL)
            return FormatString(L"%s%s", map[i].name, rest);
    }
    return DupString(native);
}

/* The name of a process that has ended, while something still refers to it. */
static WCHAR *LookupProcessName(DWORD pid)
{
    WCHAR buffer[2048];
    PROCESS_ID_INFO info = { 0 };
    const WCHAR *name;
    WCHAR *full, *result;

    info.ProcessId = (HANDLE)(ULONG_PTR)pid;
    info.ImageName.MaximumLength = sizeof(buffer);
    info.ImageName.Buffer = buffer;

    if (!pid || !NT_SUCCESS(NtQuerySystemInformation(
            (SYSTEM_INFORMATION_CLASS)CLASS_SystemProcessIdInformation, &info, sizeof(info), NULL)))
        return NULL;

    if ((full = DupUnicodeString(&info.ImageName)) == NULL)
        return NULL;
    name = wcsrchr(full, L'\\');
    result = DupString(name ? name + 1 : full);
    free(full);
    return result;
}

static WCHAR *LookupThreadName(HANDLE thread)
{
    ULONG size = 256, needed = 0;
    WCHAR *name = NULL;
    int attempt;

    for (attempt = 0; attempt < 3; attempt++)
    {
        UNICODE_STRING *buffer = malloc(size);
        NTSTATUS status;

        if (!buffer)
            return NULL;

        status = NtQueryInformationThread(thread, (THREADINFOCLASS)CLASS_ThreadNameInformation,
                                          buffer, size, &needed);
        if (NT_SUCCESS(status) && buffer->Length && buffer->Buffer && buffer->Buffer[0])
            name = DupUnicodeString(buffer);
        free(buffer);

        if (NT_SUCCESS(status) || needed <= size)
            break;
        size = needed;
    }
    return name;
}

/* "name.exe (pid)", or "name.exe (pid): thread name (tid)" if tid is not 0 */
static WCHAR *FriendlyClient(FindSearch *s, DWORD pid, DWORD tid)
{
    ProcessInfo *info = FindProcess(s, pid);
    OBJECT_ATTRIBUTES attributes = { sizeof(attributes) };
    CLIENT_ID id;
    HANDLE process, thread;
    WCHAR *foundName = NULL, *threadName = NULL, *result;
    const WCHAR *name = info && info->name && info->name[0] ? info->name : NULL;
    BOOL processEnded = FALSE, threadEnded = FALSE;
    ULONG ended = 0;

    if (!name)
        name = foundName = LookupProcessName(pid);

    id.UniqueProcess = (HANDLE)(ULONG_PTR)pid;
    id.UniqueThread = (HANDLE)(ULONG_PTR)tid;

    if (pid && NT_SUCCESS(NtOpenProcess(&process, SYNCHRONIZE, &attributes, &id)))
    {
        processEnded = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
        CloseHandle(process);
    }

    if (!tid)
    {
        result = FormatString(L"%s%s (%lu)", processEnded ? L"Terminated " : L"",
                              name ? name : L"unknown process", pid);
    }
    else
    {
        if (NT_SUCCESS(NtOpenThread(&thread, THREAD_QUERY_LIMITED_INFORMATION, &attributes, &id)))
        {
            if (NT_SUCCESS(NtQueryInformationThread(thread,
                    (THREADINFOCLASS)CLASS_ThreadIsTerminated, &ended, sizeof(ended), NULL)))
                threadEnded = ended != 0;
            threadName = LookupThreadName(thread);
            CloseHandle(thread);
        }

        result = FormatString(L"%s%s (%lu): %s%s (%lu)", processEnded ? L"Terminated " : L"",
                              name ? name : L"unknown process", pid,
                              threadEnded ? L"Terminated " : L"",
                              threadName ? threadName : L"unnamed thread", tid);
    }

    free(foundName);
    free(threadName);
    return result;
}

static WCHAR *FormatGuid(const GUID *g)
{
    return FormatString(L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                        g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1], g->Data4[2],
                        g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static WCHAR *ReadMachineText(const WCHAR *key, const WCHAR *value)
{
    WCHAR text[512];
    DWORD size = sizeof(text);

    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value,
                     RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                     NULL, text, &size) != ERROR_SUCCESS)
        return NULL;
    return DupString(text);
}

/* Hyper-V settings are stored under the GUID, without its braces. */
static WCHAR *FormatGuidKey(const WCHAR *parent, const WCHAR *guid)
{
    return FormatString(L"%s\\%.36s", parent, guid + 1);
}

static WCHAR *FormatVmName(const GUID *vm)
{
    static const struct { const GUID *id; const WCHAR *name; } known[] =
    {
        { &HV_GUID_ZERO, L"*" }, { &HV_GUID_BROADCAST, L"Broadcast" },
        { &HV_GUID_CHILDREN, L"Children" }, { &HV_GUID_LOOPBACK, L"Loopback" },
        { &HV_GUID_PARENT, L"Host" }, { &HV_GUID_SILOHOST, L"Silo Host" },
    };
    WCHAR *guid = FormatGuid(vm), *key, *name = NULL;
    HKEY handle;
    size_t i;

    if (!guid)
        return NULL;

    key = FormatGuidKey(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\HostComputeService"
                        L"\\VolatileStore\\ComputeSystem", guid);
    if (key && RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE, &handle) == ERROR_SUCCESS)
    {
        RegCloseKey(handle);
        if ((name = ReadMachineText(key, L"VmName")) == NULL &&
            (name = ReadMachineText(key, L"VmId")) == NULL)
            name = DupStringN(guid + 1, 36);
    }
    free(key);

    for (i = 0; !name && i < ARRAYSIZE(known); i++)
    {
        if (IsEqualGUID(vm, known[i].id))
            name = DupString(known[i].name);
    }

    if (name)
        free(guid);
    else
        name = guid;
    return name;
}

static WCHAR *FormatHyperVAddress(const SOCKADDR_HV *address)
{
    GUID port = address->ServiceId;
    WCHAR *service = NULL, *vm, *guid, *key, *result;

    port.Data1 = 0;
    if (IsEqualGUID(&port, &HV_GUID_VSOCK_TEMPLATE))
    {
        service = FormatString(L"VSOCK:%lu", address->ServiceId.Data1);
    }
    else if ((guid = FormatGuid(&address->ServiceId)) != NULL)
    {
        key = FormatGuidKey(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Virtualization"
                            L"\\GuestCommunicationServices", guid);
        service = key ? ReadMachineText(key, L"ElementName") : NULL;
        free(key);
        if (service)
            free(guid);
        else
            service = guid;
    }

    if (!service || IsEqualGUID(&address->VmId, &HV_GUID_ZERO))
        return service;

    vm = FormatVmName(&address->VmId);
    result = vm ? FormatString(L"%s (VM: %s)", service, vm) : NULL;
    free(service);
    free(vm);
    return result;
}

static BOOL IsKnownFamily(int family)
{
    return family == AF_UNIX || family == AF_INET || family == AF_INET6 ||
           family == AF_BTH || family == AF_HYPERV;
}

/* Returns NULL if there is no address, or its kind is not known. */
static WCHAR *FormatSocketAddress(const SOCKADDR_STORAGE *source)
{
    SOCKADDR_STORAGE address = *source;
    WCHAR text[128];
    ULONG length = ARRAYSIZE(text);

    if (!IsKnownFamily(address.ss_family))
    {
        /* Older transports, such as Bluetooth, wrap the address:
         * ULONG activity; LONG count; USHORT length; then the address, whose
         * length does not include its family. */
        const BYTE *raw = (const BYTE *)source;
        ULONG activity;
        LONG count;
        USHORT size, family;

        memcpy(&activity, raw, sizeof(activity));
        memcpy(&count, raw + 4, sizeof(count));
        memcpy(&size, raw + 8, sizeof(size));
        memcpy(&family, raw + 10, sizeof(family));

        if (!activity || count < 1 || size > sizeof(*source) - 12 || !IsKnownFamily(family))
            return NULL;

        memset(&address, 0, sizeof(address));
        memcpy(&address, raw + 10, (size_t)size + sizeof(family));
    }

    switch (address.ss_family)
    {
    case AF_INET:
        {
            const SOCKADDR_IN *in = (const SOCKADDR_IN *)&address;
            if (RtlIpv4AddressToStringExW(&in->sin_addr, in->sin_port, text, &length) == 0)
                return DupString(text);
        }
        break;
    case AF_INET6:
        {
            const SOCKADDR_IN6 *in = (const SOCKADDR_IN6 *)&address;
            if (RtlIpv6AddressToStringExW(&in->sin6_addr, in->sin6_scope_id, in->sin6_port,
                                          text, &length) == 0)
                return DupString(text);
        }
        break;
    case AF_UNIX:
        {
            const SOCKADDR_UN *un = (const SOCKADDR_UN *)&address;
            int size = (int)strnlen(un->sun_path, UNIX_PATH_MAX);
            int used = size ? MultiByteToWideChar(CP_UTF8, 0, un->sun_path, size,
                                                  text, ARRAYSIZE(text)) : 0;
            if (used)
                return DupStringN(text, (size_t)used);
        }
        break;
    case AF_BTH:
        {
            const SOCKADDR_BTH *bth = (const SOCKADDR_BTH *)&address;
            ULONGLONG a = bth->btAddr;
            return FormatString(L"(%02X:%02X:%02X:%02X:%02X:%02X):%d",
                                (UCHAR)(a >> 40), (UCHAR)(a >> 32), (UCHAR)(a >> 24),
                                (UCHAR)(a >> 16), (UCHAR)(a >> 8), (UCHAR)a, (int)bth->port);
        }
    case AF_HYPERV:
        return FormatHyperVAddress((const SOCKADDR_HV *)&address);
    }
    return NULL;
}

static const WCHAR *GetProtocolName(LONG family, LONG protocol)
{
    if (family == AF_UNIX)
        return L" UNIX";

    /* As in System Informer, protocols that a family does not know are then
     * looked up in the families after it. */
    if (family == AF_INET)
    {
        switch (protocol)
        {
        case IPPROTO_ICMP: return L" ICMP";
        case IPPROTO_TCP:  return L" TCP";
        case IPPROTO_UDP:  return L" UDP";
        case IPPROTO_RAW:  return L" RAW/IPv4";
        }
    }
    if (family == AF_INET || family == AF_INET6)
    {
        switch (protocol)
        {
        case IPPROTO_ICMPV6: return L" ICMP6";
        case IPPROTO_TCP:    return L" TCP6";
        case IPPROTO_UDP:    return L" UDP6";
        case IPPROTO_RAW:    return L" RAW/IPv6";
        }
    }
    if (family == AF_INET || family == AF_INET6 || family == AF_BTH)
    {
        switch (protocol)
        {
        case BTHPROTO_RFCOMM: return L" RFCOMM [Bluetooth]";
        case BTHPROTO_L2CAP:  return L" L2CAP [Bluetooth]";
        }
    }
    if ((family == AF_INET || family == AF_INET6 || family == AF_BTH || family == AF_HYPERV) &&
        protocol == HV_PROTOCOL_RAW)
        return L" Hyper-V RAW";

    return L"";
}

static WCHAR *FriendlySocket(const SocketInfo *info)
{
    static const WCHAR *const states[] =
    {
        L" Initializing", L" Open", L" Bound", L" Bound (specific)", L" Connected", L" Closing"
    };
    const WCHAR *state = L"", *protocol = L"";
    WCHAR *local = info->hasLocal ? FormatSocketAddress(&info->local) : NULL;
    WCHAR *remote = info->hasRemote ? FormatSocketAddress(&info->remote) : NULL;
    WCHAR *result = NULL;

    if (info->hasShared)
    {
        LONG value = info->shared.values[0];

        if (value >= -1 && value < (LONG)ARRAYSIZE(states) - 1)
            state = states[value + 1];
        protocol = GetProtocolName(info->shared.values[1], info->shared.values[3]);
    }

    if (*state || *protocol || local || remote)
        result = FormatString(L"AFD socket:%s%s%s%s%s%s", state, protocol,
                              local ? L" on " : L"", local ? local : L"",
                              remote ? L" to " : L"", remote ? remote : L"");
    free(local);
    free(remote);
    return result;
}

/* At most two decimals, without trailing zeros: 0.98 kB, 32 kB, 1.5 MB */
static WCHAR *FormatSize(ULONGLONG size)
{
    static const WCHAR *const units[] = { L"B", L"kB", L"MB", L"GB", L"TB", L"PB", L"EB" };
    WCHAR number[64], separator[8] = L".";
    WCHAR *end, *point;
    double value = (double)size;
    size_t unit = 0;

    if (!size)
        return DupString(L"0");

    while (value >= 1000 && unit + 1 < ARRAYSIZE(units))
    {
        value /= 1024;
        unit++;
    }

    swprintf_s(number, ARRAYSIZE(number), L"%.2f", value);
    for (end = number + wcslen(number); end[-1] == L'0'; end--)
        end[-1] = 0;
    if (end[-1] == L'.')
        end[-1] = 0;

    /* Use the user's decimal separator. */
    if (!GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, separator, ARRAYSIZE(separator)))
        wcscpy_s(separator, ARRAYSIZE(separator), L".");
    if ((point = wcschr(number, L'.')) != NULL)
    {
        *point = 0;
        return FormatString(L"%s%s%s %s", number, separator, point + 1, units[unit]);
    }
    return FormatString(L"%s %s", number, units[unit]);
}

/* Returns FALSE if the section should be left out. */
static BOOL DescribeSection(FindSearch *s, HANDLE process, HANDLE handle, WCHAR **name)
{
    HANDLE section;
    SECTION_BASIC info = { 0 };
    PVOID view = NULL;
    SIZE_T viewSize = 4096;
    WCHAR *path;
    BOOL mapped;

    if (!DuplicateHandle(process, handle, GetCurrentProcess(), &section,
                         SECTION_QUERY | SECTION_MAP_READ, FALSE, 0))
        return FALSE;

    /* Mapping a view is the only way to learn which file is behind it. System
     * Informer passes MEM_MAPPED, which fails for most files, and then shows
     * the size instead. An exact file search has to find the file, so it maps
     * the section in the normal way. */
    if (s->path)
    {
        view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 1);
        mapped = view != NULL;
    }
    else
    {
        mapped = NT_SUCCESS(NtMapViewOfSection(section, GetCurrentProcess(), &view, 0, 0, NULL,
                                               &viewSize, 2 /* ViewUnmap */, MEM_MAPPED,
                                               PAGE_READONLY));
    }

    if (mapped)
    {
        if ((path = malloc(MAX_NATIVE_PATH * sizeof(WCHAR))) != NULL &&
            GetMappedFileNameW(GetCurrentProcess(), view, path, MAX_NATIVE_PATH))
        {
            *name = s->path ? FriendlyPath(s, path) : ResolveDevice(s, path);
            if (!*name)
                *name = DupString(L"");
        }
        free(path);
        UnmapViewOfFile(view);
    }

    if (!*name && NT_SUCCESS(NtQuerySection(section, CLASS_SectionBasicInformation,
                                            &info, sizeof(info), NULL)))
    {
        const WCHAR *kind = L"Unknown";
        WCHAR *size = FormatSize((ULONGLONG)info.MaximumSize.QuadPart);

        if (info.AllocationAttributes & SEC_COMMIT)       kind = L"Commit";
        else if (info.AllocationAttributes & SEC_FILE)    kind = L"File";
        else if (info.AllocationAttributes & SEC_IMAGE)   kind = L"Image";
        else if (info.AllocationAttributes & SEC_RESERVE) kind = L"Reserve";

        if (size)
            *name = FormatString(L"%s (%s)", kind, size);
        free(size);
    }

    CloseHandle(section);
    return *name != NULL;
}

/* Account lookups can go over the network, so cache them per search. The name
 * is empty if the account is not known. */
static WCHAR *LookupSid(FindSearch *s, PSID sid)
{
    WCHAR user[256], domain[256];
    DWORD userLength = ARRAYSIZE(user), domainLength = ARRAYSIZE(domain);
    SID_NAME_USE use;
    SidName *entry;
    WCHAR *name;

    EnterCriticalSection(&s->lock);
    for (entry = s->sidNames; entry && !EqualSid(entry->sid, sid); entry = entry->next)
        ;
    LeaveCriticalSection(&s->lock); /* entries are never removed or changed */

    if (entry)
        return DupString(entry->name);

    if (LookupAccountSidW(NULL, sid, user, &userLength, domain, &domainLength, &use) &&
        use != SidTypeInvalid && use != SidTypeUnknown)
        name = domain[0] ? FormatString(L"%s\\%s", domain, user) : DupString(user);
    else
        name = DupString(L"");

    if (name && (entry = calloc(1, sizeof(*entry))) != NULL)
    {
        entry->name = DupString(name);

        if (entry->name && CopySid(sizeof(entry->sid), entry->sid, sid))
        {
            EnterCriticalSection(&s->lock);
            entry->next = s->sidNames;
            s->sidNames = entry;
            LeaveCriticalSection(&s->lock);
        }
        else
        {
            free(entry->name);
            free(entry);
        }
    }
    return name;
}

static BOOL DescribeToken(FindSearch *s, HANDLE process, HANDLE handle, WCHAR **name)
{
    union { TOKEN_USER user; BYTE raw[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } info;
    TOKEN_STATISTICS stats = { 0 };
    HANDLE token;
    DWORD size;
    WCHAR *account = NULL;
    BOOL ok;

    if (!DuplicateHandle(process, handle, GetCurrentProcess(), &token, TOKEN_QUERY, FALSE, 0))
        return FALSE;

    ok = GetTokenInformation(token, TokenUser, &info, sizeof(info), &size);
    if (ok)
    {
        GetTokenInformation(token, TokenStatistics, &stats, sizeof(stats), &size);
        account = LookupSid(s, info.user.User.Sid);

        if (account && account[0])
            *name = FormatString(L"%s: 0x%lx (%s)", account, stats.AuthenticationId.LowPart,
                                 stats.TokenType == TokenPrimary ? L"Primary" : L"Impersonation");
        free(account);
    }

    CloseHandle(token);
    return ok;
}

/* Kernel transaction objects. Windows may not have these functions. */
typedef NTSTATUS (NTAPI *TransactionQuery)(HANDLE handle, int infoClass, PVOID buffer,
                                           ULONG length, PULONG returnLength);

/* fixedSize is 0 for information that ends with text. Otherwise, Windows only
 * accepts that exact size. */
static void *QueryTransaction(const char *function, HANDLE handle, int infoClass, ULONG fixedSize)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    TransactionQuery query = ntdll ? (TransactionQuery)(void *)GetProcAddress(ntdll, function) : NULL;
    ULONG size;

    /* The text is limited to 64K. */
    for (size = fixedSize ? fixedSize : 1024; query && size <= 0x40000; size *= 4)
    {
        void *buffer = calloc(1, size);
        NTSTATUS status;

        if (!buffer)
            return NULL;
        status = query(handle, infoClass, buffer, size, NULL);
        if (NT_SUCCESS(status))
            return buffer;
        free(buffer);
        if (fixedSize || (status != ST_BUFFER_OVERFLOW && status != ST_BUFFER_TOO_SMALL &&
                          status != ST_INFO_LENGTH_MISMATCH))
            break;
    }
    return NULL;
}

static BOOL DescribeTransaction(FindSearch *s, HANDLE process, HANDLE handle,
                                const WCHAR *type, WCHAR **name)
{
    void *info = NULL, *text = NULL;
    HANDLE copy;

    /* Each kind's "query information" right has the value 1. */
    if (!DuplicateHandle(process, handle, GetCurrentProcess(), &copy,
                         TRANSACTION_QUERY_INFORMATION, FALSE, 0))
        return FALSE;

    if (wcscmp(type, L"TmEn") == 0)
    {
        if ((info = QueryTransaction("NtQueryInformationEnlistment", copy,
                                     EnlistmentBasicInformation,
                                     sizeof(ENLISTMENT_BASIC_INFORMATION))) != NULL)
            *name = FormatGuid(&((ENLISTMENT_BASIC_INFORMATION *)info)->EnlistmentId);
    }
    else if (wcscmp(type, L"TmRm") == 0)
    {
        RESOURCEMANAGER_BASIC_INFORMATION *rm = info = QueryTransaction(
            "NtQueryInformationResourceManager", copy, ResourceManagerBasicInformation, 0);
        if (rm)
            *name = rm->DescriptionLength
                ? DupStringN(rm->Description, rm->DescriptionLength / sizeof(WCHAR))
                : FormatGuid(&rm->ResourceManagerId);
    }
    else if (wcscmp(type, L"TmTm") == 0)
    {
        TRANSACTIONMANAGER_LOGPATH_INFORMATION *log = text = QueryTransaction(
            "NtQueryInformationTransactionManager", copy, TransactionManagerLogPathInformation, 0);
        WCHAR *path = log && log->LogPathLength
            ? DupStringN(log->LogPath, log->LogPathLength / sizeof(WCHAR)) : NULL;

        if (path)
            *name = FriendlyModulePath(s, path);
        else if ((info = QueryTransaction("NtQueryInformationTransactionManager", copy,
                                          TransactionManagerBasicInformation,
                                          sizeof(TRANSACTIONMANAGER_BASIC_INFORMATION))) != NULL)
            *name = FormatGuid(&((TRANSACTIONMANAGER_BASIC_INFORMATION *)info)->TmIdentity);
        free(path);
    }
    else
    {
        TRANSACTION_PROPERTIES_INFORMATION *properties = text = QueryTransaction(
            "NtQueryInformationTransaction", copy, TransactionPropertiesInformation, 0);

        if (properties && properties->DescriptionLength)
            *name = DupStringN(properties->Description, properties->DescriptionLength / sizeof(WCHAR));
        else if ((info = QueryTransaction("NtQueryInformationTransaction", copy,
                                          TransactionBasicInformation,
                                          sizeof(TRANSACTION_BASIC_INFORMATION))) != NULL)
            *name = FormatGuid(&((TRANSACTION_BASIC_INFORMATION *)info)->TransactionId);
    }

    free(info);
    free(text);
    CloseHandle(copy);
    return *name != NULL;
}

/* Gets the friendly name of anything but a file. Returns FALSE if the object
 * should be left out. If *name is still NULL, use the native name. */
static BOOL DescribeObject(FindSearch *s, HANDLE process, HANDLE handle,
                           const WCHAR *type, const WCHAR *native, WCHAR **name)
{
    BOOL isSection = wcscmp(type, L"Section") == 0;
    HANDLE copy;

    if (wcscmp(type, L"Process") == 0)
    {
        DWORD pid;

        if (!DuplicateHandle(process, handle, GetCurrentProcess(), &copy,
                             PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 0))
            return FALSE;
        pid = GetProcessId(copy);
        CloseHandle(copy);
        if (pid)
            *name = FriendlyClient(s, pid, 0);
        return pid != 0;
    }

    if (wcscmp(type, L"Thread") == 0)
    {
        DWORD pid, tid;

        if (!DuplicateHandle(process, handle, GetCurrentProcess(), &copy,
                             THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0))
            return FALSE;
        pid = GetProcessIdOfThread(copy);
        tid = GetThreadId(copy);
        CloseHandle(copy);
        if (tid)
            *name = FriendlyClient(s, pid, tid);
        return tid != 0;
    }

    if (wcscmp(type, L"Token") == 0)
        return DescribeToken(s, process, handle, name);

    if (!native[0])
    {
        if (isSection)
            return DescribeSection(s, process, handle, name);

        /* These are listed even though only a driver could name them. Any
         * other object without a name is left out. */
        return wcscmp(type, L"ALPC Port") == 0 || wcscmp(type, L"EtwRegistration") == 0;
    }

    if (wcscmp(type, L"Key") == 0)
        *name = FriendlyKey(s, native);
    else if (wcscmp(type, L"TmEn") == 0 || wcscmp(type, L"TmRm") == 0 ||
             wcscmp(type, L"TmTm") == 0 || wcscmp(type, L"TmTx") == 0)
        return DescribeTransaction(s, process, handle, type, name);

    return TRUE;
}

/* ------------------------------------------------------------------------ */
/* Matching and results                                                      */
/* ------------------------------------------------------------------------ */

static BOOL MatchText(FindSearch *s, const WCHAR *value)
{
    if (!s->textLength)
        return TRUE;
    return value && FindStringOrdinal(FIND_FROMSTART, value, -1, s->text, s->textLength,
                                      !s->matchCase) >= 0;
}

static void AddPathName(FindSearch *s, WCHAR *name)
{
    if (name && s->pathNameCount < ARRAYSIZE(s->pathNames))
        s->pathNames[s->pathNameCount++] = name;
    else
        free(name);
}

/* Removes the extended-length prefix, which results never have. */
static WCHAR *PlainPath(const WCHAR *path)
{
    if (_wcsnicmp(path, L"\\\\?\\UNC\\", 8) == 0)
        return FormatString(L"\\\\%s", path + 8);
    return DupString(wcsncmp(path, L"\\\\?\\", 4) == 0 ? path + 4 : path);
}

/* Collects the names the file may be found under. The kernel reports the real
 * location, so short names, links and substituted drives must be resolved. */
static void LoadPathNames(FindSearch *s)
{
    WCHAR *buffer = malloc(MAX_NATIVE_PATH * sizeof(WCHAR));
    WCHAR *full = NULL, *open = NULL;
    HANDLE file;
    DWORD length;

    if (!buffer)
        return;

    length = GetFullPathNameW(s->path, MAX_NATIVE_PATH, buffer, NULL);
    if (length && length < MAX_NATIVE_PATH)
        full = PlainPath(buffer);

    /* The prefix allows long paths. Only files are opened, never devices. */
    if (full && iswalpha(full[0]) && full[1] == L':' && full[2] == L'\\')
        open = FormatString(L"\\\\?\\%s", full);
    else if (full && full[0] == L'\\' && full[1] == L'\\' && full[2] != L'.' && full[2] != L'?')
        open = FormatString(L"\\\\?\\UNC\\%s", full + 2);
    AddPathName(s, full);

    if (open)
    {
        length = GetLongPathNameW(open, buffer, MAX_NATIVE_PATH);
        if (length && length < MAX_NATIVE_PATH)
            AddPathName(s, PlainPath(buffer));

        /* Asking for no access works even if the file is locked. */
        file = CreateFileW(open, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (file != INVALID_HANDLE_VALUE)
        {
            length = GetFinalPathNameByHandleW(file, buffer, MAX_NATIVE_PATH, VOLUME_NAME_NT);
            if (length && length < MAX_NATIVE_PATH)
                AddPathName(s, DupString(buffer));
            length = GetFinalPathNameByHandleW(file, buffer, MAX_NATIVE_PATH, VOLUME_NAME_DOS);
            if (length && length < MAX_NATIVE_PATH)
                AddPathName(s, PlainPath(buffer));
            CloseHandle(file);
        }
        free(open);
    }
    free(buffer);
}

static BOOL MatchPath(FindSearch *s, const WCHAR *value)
{
    size_t valueLength = wcslen(value);
    int i;

    for (i = 0; i < s->pathNameCount; i++)
    {
        size_t length = wcslen(s->pathNames[i]);
        BOOL slash = length && s->pathNames[i][length - 1] == L'\\';
        BOOL boundary;

        /* "C:\Folder\" is "C:\Folder", but "C:\" stays as it is. */
        if (s->folder && slash && length > 3)
        {
            length--;
            slash = FALSE;
        }
        if (!length || length > valueLength)
            continue;

        /* "file:stream" is part of the file, and also stops it being deleted.
         * In a folder, only whole names count: "C:\Docs" is not "C:\Docs2". */
        boundary = value[length] == 0 || value[length] == L':' ||
                   (s->folder && (value[length] == L'\\' || slash));
        if (boundary && CompareStringOrdinal(value, (int)length, s->pathNames[i], (int)length,
                                             TRUE) == CSTR_EQUAL)
            return TRUE;
    }
    return FALSE;
}

static BOOL MatchNames(FindSearch *s, const WCHAR *friendly, const WCHAR *native)
{
    if (s->path)
        return MatchPath(s, friendly) || MatchPath(s, native);
    return MatchText(s, friendly) || MatchText(s, native);
}

static BOOL MatchNumber(FindSearch *s, ULONG_PTR value)
{
    return s->hasNumber && value && value == s->number;
}

static void FreeResult(FindResult *r)
{
    if (r)
    {
        free(r->processName);
        free(r->typeName);
        free(r->name);
        free(r->originalName);
        free(r);
    }
}

/* Takes ownership of name and originalName, even on failure. */
static void AddResult(FindSearch *s, const FindResult *values, const ProcessInfo *process,
                      const WCHAR *typeName, WCHAR *name, WCHAR *originalName)
{
    FindResult *r = malloc(sizeof(*r));
    BOOL added = FALSE;

    if (!r)
    {
        free(name);
        free(originalName);
        return;
    }

    *r = *values;
    r->pid = process->pid;
    r->processCreateTime = process->createTime;
    r->processName = DupString(process->name ? process->name : L"");
    r->typeName = DupString(typeName);
    r->name = name;
    r->originalName = originalName;

    if (r->processName && r->typeName && r->name && r->originalName)
    {
        EnterCriticalSection(&s->lock);
        if (s->count == s->capacity)
        {
            size_t capacity = s->capacity ? s->capacity * 2 : 1024;
            FindResult **grown = realloc(s->results, capacity * sizeof(*grown));

            if (grown)
            {
                s->results = grown;
                s->capacity = capacity;
            }
        }
        if (s->count < s->capacity)
        {
            s->results[s->count++] = r;
            added = TRUE;
        }
        LeaveCriticalSection(&s->lock);
    }

    if (!added)
        FreeResult(r);
}

/* ------------------------------------------------------------------------ */
/* Handles                                                                   */
/* ------------------------------------------------------------------------ */

/* Gets the native name of a handle in this process. *name is set to a heap
 * string, which is empty if the object has no name. */
static QueryOutcome QueryName(QueryWorker **worker, HANDLE handle, BOOL isFile, WCHAR **name)
{
    *name = NULL;

    if (isFile)
    {
        QueryOutcome outcome = RunQuery(worker, OP_NAME, handle);

        if (outcome != QUERY_DONE)
            return outcome;
        if (NT_SUCCESS((*worker)->status))
            *name = DupUnicodeString(&(*worker)->u.name);
    }
    else
    {
        /* Only file objects can block, so query everything else directly. */
        ULONG size = 1024, needed = 0;
        int attempt;

        for (attempt = 0; attempt < 4; attempt++)
        {
            UNICODE_STRING *buffer = malloc(size);
            NTSTATUS status;

            if (!buffer)
                break;

            status = NtQueryObject(handle, (OBJECT_INFORMATION_CLASS)CLASS_ObjectNameInformation,
                                   buffer, size, &needed);
            if (NT_SUCCESS(status))
                *name = DupUnicodeString(buffer);
            free(buffer);

            if (NT_SUCCESS(status) || needed <= size)
                break;
            size = needed;
        }
    }

    if (!*name)
        *name = DupString(L"");
    return QUERY_DONE;
}

static void SearchHandle(FindSearch *s, QueryWorker **worker, const HANDLE_ENTRY *entry)
{
    const WCHAR *type = entry->ObjectTypeIndex < MAX_TYPES ? s->types[entry->ObjectTypeIndex] : NULL;
    HANDLE source = (HANDLE)entry->HandleValue;
    HANDLE handle;
    ProcessInfo *process;
    QueryOutcome outcome;
    WCHAR *native, *friendly = NULL;
    BOOL isFile, numberMatch, found;

    if (!type)
        type = L"Unknown";

    /* As in System Informer, a handle value or address matches any type. Check
     * the type before anything else, as it avoids touching most handles. */
    numberMatch = MatchNumber(s, entry->HandleValue) || MatchNumber(s, (ULONG_PTR)entry->Object);
    if (!numberMatch && s->type && _wcsicmp(type, s->type) != 0)
        return;
    if (s->path && wcscmp(type, L"File") != 0 && wcscmp(type, L"Section") != 0)
        return;

    process = FindProcess(s, entry->UniqueProcessId);
    if (!process || !process->dupHandle)
        return;

    if (!DuplicateHandle(process->dupHandle, source, GetCurrentProcess(), &handle,
                         0, FALSE, DUPLICATE_SAME_ACCESS))
        return;

    isFile = wcscmp(type, L"File") == 0;
    outcome = QueryName(worker, handle, isFile, &native);
    found = outcome == QUERY_DONE && native;

    if (found && isFile && SkipPathPrefix(native, L"\\Device\\Afd"))
    {
        outcome = RunQuery(worker, OP_SOCKET, handle);
        if (outcome == QUERY_DONE)
            friendly = FriendlySocket(&(*worker)->socket);
    }

    if (outcome != QUERY_DONE)
        InterlockedIncrement(&s->timeouts);
    if (outcome != QUERY_STUCK)
        CloseHandle(handle);

    if (found && isFile)
    {
        found = native[0] != 0;
        if (found && !friendly)
            friendly = FriendlyPath(s, native);
    }
    else if (found)
    {
        found = DescribeObject(s, process->dupHandle, source, type, native, &friendly);
    }
    if (found && !friendly)
        friendly = DupString(native);

    if (found && friendly && (numberMatch || MatchNames(s, friendly, native)))
    {
        FindResult values = { 0 };

        values.kind = FIND_HANDLE;
        values.handle = entry->HandleValue;
        values.object = (ULONG_PTR)entry->Object;
        values.access = entry->GrantedAccess;
        values.attributes = entry->HandleAttributes;
        AddResult(s, &values, process, type, friendly, native);
    }
    else
    {
        free(friendly);
        free(native);
    }
}

/* ------------------------------------------------------------------------ */
/* DLLs, mapped images and mapped files                                      */
/* ------------------------------------------------------------------------ */

static void CheckModule(FindSearch *s, const ProcessInfo *process, FindKind kind,
                        const WCHAR *type, ULONG_PTR base, const WCHAR *native)
{
    WCHAR *friendly = FriendlyModulePath(s, native);

    if (friendly && (MatchNumber(s, base) || MatchNames(s, friendly, native)))
    {
        FindResult values = { 0 };

        values.kind = kind;
        values.handle = base;
        AddResult(s, &values, process, type, friendly, DupString(native));
    }
    else
    {
        free(friendly);
    }
}

static void SearchDrivers(FindSearch *s, const ProcessInfo *process)
{
    void *buffer;
    KERNEL_MODULES *modules;
    ULONG_PTR placeholder = 0xFFFFFFFF80000000;
    ULONG i;

    if (!NT_SUCCESS(QuerySystem(CLASS_SystemModuleInformation, &buffer)))
        return;
    modules = buffer;

    /* Recent versions of Windows hide the addresses (as 0) unless elevated.
     * Like System Informer, make up distinct ones. They are not real. */
    for (i = 0; i < modules->NumberOfModules && !s->cancel; i++)
    {
        const KERNEL_MODULE *module = &modules->Modules[i];
        WCHAR path[ARRAYSIZE(module->FullPathName) + 1];
        WCHAR full[ARRAYSIZE(path) + 32];
        int length = MultiByteToWideChar(CP_ACP, 0, (const char *)module->FullPathName,
                                         (int)strnlen((const char *)module->FullPathName,
                                                      sizeof(module->FullPathName)),
                                         path, ARRAYSIZE(path) - 1);
        path[length] = 0;

        swprintf_s(full, ARRAYSIZE(full), L"%s%s",
                   module->OffsetToFileName ? L"" : L"\\SystemRoot\\System32\\drivers\\", path);
        CheckModule(s, process, FIND_MODULE, L"DLL",
                    module->ImageBase ? (ULONG_PTR)module->ImageBase : placeholder, full);
        placeholder += module->ImageSize;
    }

    free(buffer);
}

static int __cdecl CompareModules(const void *a, const void *b)
{
    ULONG_PTR x = (ULONG_PTR)*(const HMODULE *)a;
    ULONG_PTR y = (ULONG_PTR)*(const HMODULE *)b;

    return (x > y) - (x < y);
}

/* Returns the sorted base addresses in the loader lists (64-bit and WOW64). */
static HMODULE *LoadModuleList(HANDLE process, size_t *count)
{
    DWORD size = 1024 * sizeof(HMODULE);
    int attempt;

    *count = 0;

    for (attempt = 0; attempt < 4; attempt++)
    {
        DWORD needed = 0;
        HMODULE *modules = malloc(size);

        if (!modules)
            return NULL;

        if (!EnumProcessModulesEx(process, modules, size, &needed, LIST_MODULES_ALL))
        {
            free(modules);
            return NULL;
        }
        if (needed <= size)
        {
            *count = needed / sizeof(HMODULE);
            qsort(modules, *count, sizeof(HMODULE), CompareModules);
            return modules;
        }

        free(modules);
        size = needed + 64 * sizeof(HMODULE);
    }
    return NULL;
}

static void SearchProcess(FindSearch *s, const ProcessInfo *info, WCHAR *path)
{
    HANDLE process;
    HMODULE *modules;
    size_t moduleCount;
    MEMORY_BASIC_INFORMATION region;
    BYTE *address = NULL;
    void *lastAllocation = NULL;

    if (info->pid == 4)
    {
        SearchDrivers(s, info);
        return;
    }
    if (info->pid == 0)
        return;

    process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, info->pid);
    if (!process)
        process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, info->pid);
    if (!process)
        return;

    modules = LoadModuleList(process, &moduleCount);

    /* One walk finds everything that is backed by a file. The loader list is
     * only needed to tell real DLLs from images mapped in some other way. */
    while (!s->cancel && VirtualQueryEx(process, address, &region, sizeof(region)) == sizeof(region))
    {
        BYTE *next = (BYTE *)region.BaseAddress + region.RegionSize;

        if ((region.Type == MEM_IMAGE || region.Type == MEM_MAPPED) &&
            region.AllocationBase != lastAllocation)
        {
            lastAllocation = region.AllocationBase;

            if (GetMappedFileNameW(process, region.AllocationBase, path, MAX_NATIVE_PATH))
            {
                HMODULE key = (HMODULE)region.AllocationBase;
                FindKind kind = FIND_MAPPED;
                const WCHAR *type = L"Mapped file";

                if (modules && bsearch(&key, modules, moduleCount, sizeof(key), CompareModules))
                {
                    kind = FIND_MODULE;
                    type = L"DLL";
                }
                else if (region.Type == MEM_IMAGE)
                {
                    type = L"Mapped image";
                }

                CheckModule(s, info, kind, type, (ULONG_PTR)region.AllocationBase, path);
            }
        }

        if (next <= address)
            break;
        address = next;
    }

    free(modules);
    CloseHandle(process);
}

/* ------------------------------------------------------------------------ */
/* Threads                                                                   */
/* ------------------------------------------------------------------------ */

static unsigned __stdcall PoolThread(void *parameter)
{
    FindSearch *s = parameter;
    QueryWorker *worker = NULL;
    WCHAR *path;

    while (!s->cancel)
    {
        LONG64 i = InterlockedIncrement64(&s->nextHandle) - 1;

        if ((ULONG_PTR)i >= s->handles->NumberOfHandles)
            break;
        SearchHandle(s, &worker, &s->handles->Handles[i]);
    }
    FreeWorker(worker);

    if ((!s->type || _wcsicmp(s->type, L"File") == 0) &&
        (path = malloc(MAX_NATIVE_PATH * sizeof(WCHAR))) != NULL)
    {
        while (!s->cancel)
        {
            LONG64 i = InterlockedIncrement64(&s->nextProcess) - 1;

            if ((size_t)i >= s->processCount)
                break;
            SearchProcess(s, &s->processes[i], path);
        }
        free(path);
    }
    return 0;
}

static void RunSearch(FindSearch *s)
{
    HANDLE threads[POOL_THREADS];
    DWORD started = 0, i;
    void *buffer;
    NTSTATUS status;

    if (!LoadTypes(s->types))
    {
        s->error = ERROR_NOT_ENOUGH_MEMORY;
        return;
    }

    /* Before the snapshot, so that it does not include our own handle. */
    if (s->path)
    {
        LoadPathNames(s);
        if (!s->pathNameCount)
        {
            s->error = ERROR_BAD_PATHNAME;
            return;
        }
    }

    /* Handles first, then processes, so that every owner that is still
     * running is in the process list. */
    status = QuerySystem(CLASS_SystemExtendedHandleInformation, &buffer);
    if (!NT_SUCCESS(status))
    {
        s->error = RtlNtStatusToDosError(status);
        return;
    }
    s->handles = buffer;

    if (!LoadProcesses(s))
        return;
    LoadPathPrefixes(s);

    for (i = 0; i < POOL_THREADS; i++)
    {
        HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, PoolThread, s, 0, NULL);
        if (thread)
            threads[started++] = thread;
    }

    if (!started)
        PoolThread(s);

    for (i = 0; i < started; i++)
    {
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
    }
}

static unsigned __stdcall SearchThread(void *parameter)
{
    FindSearch *s = parameter;
    size_t i;

    RunSearch(s);

    /* Do not hold on to other processes while the results are on screen. */
    for (i = 0; i < s->processCount; i++)
    {
        if (s->processes[i].dupHandle)
            CloseHandle(s->processes[i].dupHandle);
        s->processes[i].dupHandle = NULL;
    }
    free(s->handles);
    s->handles = NULL;

    /* Which search finished: the thread ends a moment after this. */
    if (s->notify)
        PostMessageW(s->notify, s->message, 0, (LPARAM)s);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Public API                                                                */
/* ------------------------------------------------------------------------ */

BOOL Find_EnableDebugPrivilege(void)
{
    TOKEN_PRIVILEGES privileges = { 0 };
    HANDLE token;
    BOOL ok;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token))
        return FALSE;

    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    /* AdjustTokenPrivileges succeeds even if it could not assign anything. */
    ok = LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &privileges.Privileges[0].Luid) &&
         AdjustTokenPrivileges(token, FALSE, &privileges, 0, NULL, NULL) &&
         GetLastError() == ERROR_SUCCESS;

    CloseHandle(token);
    return ok;
}

/* Follows System Informer: an optional sign, which is ignored, then decimal
 * digits, or a prefix such as 0x and digits in that base. */
static BOOL ParseNumber(const WCHAR *text, ULONGLONG *value)
{
    static const struct { WCHAR prefix; ULONG base; } bases[] =
    {
        { L'x', 16 }, { L'o', 8 }, { L'b', 2 }, { L't', 3 },
        { L'q', 4 }, { L'w', 12 }, { L'r', 32 },
    };
    ULONG base = 10;
    size_t i;

    *value = 0;
    if (!*text)
        return FALSE;
    if (*text == L'-' || *text == L'+')
        text++;

    for (i = 0; text[0] == L'0' && i < ARRAYSIZE(bases); i++)
    {
        if ((text[1] | 0x20) == bases[i].prefix)
        {
            base = bases[i].base;
            text += 2;
            break;
        }
    }

    for (; *text; text++)
    {
        ULONG digit = *text >= L'0' && *text <= L'9' ? (ULONG)(*text - L'0') :
                      *text >= L'a' && *text <= L'z' ? (ULONG)(*text - L'a') + 10 :
                      *text >= L'A' && *text <= L'Z' ? (ULONG)(*text - L'A') + 10 : MAXDWORD;
        if (digit >= base)
            return FALSE;
        *value = *value * base + digit;
    }
    return TRUE;
}

FindSearch *Find_Start(const FindOptions *options, HWND notify, UINT message)
{
    FindSearch *s = calloc(1, sizeof(*s));

    if (!s)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }

    InitializeCriticalSection(&s->lock);
    s->matchCase = options->matchCase;
    s->notify = notify;
    s->message = message;
    s->text = DupString(options->text ? options->text : L"");
    if (options->type)
        s->type = DupString(options->type);
    if (options->path)
    {
        s->path = DupString(options->path);
        s->folder = options->folder;
    }

    if (!s->text || (options->type && !s->type) || (options->path && !s->path))
    {
        Find_Free(s);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }

    s->textLength = (int)wcslen(s->text);
    s->hasNumber = !s->path && ParseNumber(s->text, &s->number);

    s->thread = (HANDLE)_beginthreadex(NULL, 0, SearchThread, s, 0, NULL);
    if (!s->thread)
    {
        Find_Free(s);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    return s;
}

void Find_Cancel(FindSearch *s)
{
    InterlockedExchange(&s->cancel, 1);
}

BOOL Find_Wait(FindSearch *s, DWORD milliseconds)
{
    return WaitForSingleObject(s->thread, milliseconds) == WAIT_OBJECT_0;
}

void Find_Free(FindSearch *s)
{
    size_t i;

    if (!s)
        return;

    if (s->thread)
    {
        Find_Cancel(s);
        WaitForSingleObject(s->thread, INFINITE);
        CloseHandle(s->thread);
    }

    for (i = 0; i < s->count; i++)
        FreeResult(s->results[i]);
    free(s->results);

    for (i = 0; i < s->processCount; i++)
        free(s->processes[i].name);
    free(s->processes);

    for (i = 0; i < MAX_TYPES; i++)
        free(s->types[i]);

    while (s->sidNames)
    {
        SidName *next = s->sidNames->next;
        free(s->sidNames->name);
        free(s->sidNames);
        s->sidNames = next;
    }

    while (s->pathNameCount)
        free(s->pathNames[--s->pathNameCount]);
    while (s->mountCount)
    {
        free(s->mounts[--s->mountCount].device);
        free(s->mounts[s->mountCount].link);
    }
    free(s->mounts);

    free(s->userKey);
    free(s->userClassesKey);
    free(s->path);
    free(s->text);
    free(s->type);
    DeleteCriticalSection(&s->lock);
    free(s);
}

size_t Find_Count(FindSearch *s)
{
    size_t count;

    EnterCriticalSection(&s->lock);
    count = s->count;
    LeaveCriticalSection(&s->lock);
    return count;
}

const FindResult *Find_Get(FindSearch *s, size_t index)
{
    const FindResult *result;

    EnterCriticalSection(&s->lock);
    result = index < s->count ? s->results[index] : NULL;
    LeaveCriticalSection(&s->lock);
    return result;
}

DWORD Find_Error(FindSearch *s)
{
    return s->error;
}

LONG Find_TimeoutCount(FindSearch *s)
{
    return s->timeouts;
}

BOOL Find_IsCriticalProcess(const FindResult *r)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r->pid);
    BOOL critical = TRUE;

    if (process)
    {
        if (!IsProcessCritical(process, &critical))
            critical = TRUE;
        CloseHandle(process);
    }
    return critical;
}

/* Checks that a duplicate of the handle has the type and name that were found. */
static DWORD VerifyHandle(const FindResult *r, HANDLE handle)
{
    union { OBJECT_TYPE_ENTRY type; BYTE raw[2048]; } info;
    QueryWorker *worker = NULL;
    QueryOutcome outcome;
    WCHAR *type, *name;
    DWORD error = FIND_ERROR_STALE;

    if (!NT_SUCCESS(NtQueryObject(handle, (OBJECT_INFORMATION_CLASS)CLASS_ObjectTypeInformation,
                                  &info, sizeof(info), NULL)))
    {
        CloseHandle(handle);
        return FIND_ERROR_STALE;
    }

    type = DupUnicodeString(&info.type.TypeName);
    outcome = QueryName(&worker, handle, wcscmp(r->typeName, L"File") == 0, &name);

    /* A name that timed out during the search was recorded as empty. */
    if (type && wcscmp(type, r->typeName) == 0 &&
        wcscmp(name ? name : L"", r->originalName) == 0)
        error = ERROR_SUCCESS;

    free(type);
    free(name);
    FreeWorker(worker);
    if (outcome != QUERY_STUCK)
        CloseHandle(handle);
    return error;
}

DWORD Find_CloseHandle(const FindResult *r)
{
    FILETIME created, exited, kernel, user;
    HANDLE process, copy;
    DWORD error;

    if (r->kind != FIND_HANDLE)
        return ERROR_INVALID_PARAMETER;
    if (r->attributes & FIND_ATTR_PROTECT_CLOSE)
        return ERROR_ACCESS_DENIED;

    process = OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r->pid);
    if (!process)
        return GetLastError() == ERROR_INVALID_PARAMETER ? FIND_ERROR_STALE : GetLastError();

    /* PIDs and handle values are both reused quickly. The results may be
     * minutes old, so make sure this is still the same process and object. */
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user))
        error = GetLastError();
    else if ((((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime) !=
             r->processCreateTime)
        error = FIND_ERROR_STALE;
    else if (!DuplicateHandle(process, (HANDLE)r->handle, GetCurrentProcess(), &copy,
                              0, FALSE, DUPLICATE_SAME_ACCESS))
        error = GetLastError() == ERROR_INVALID_HANDLE ? FIND_ERROR_STALE : GetLastError();
    else
        error = VerifyHandle(r, copy); /* closes copy */

    if (error == ERROR_SUCCESS &&
        !DuplicateHandle(process, (HANDLE)r->handle, NULL, NULL, 0, FALSE, DUPLICATE_CLOSE_SOURCE))
        error = GetLastError();

    CloseHandle(process);
    return error;
}

/* ------------------------------------------------------------------------ */
/* Ending a process                                                          */
/* ------------------------------------------------------------------------ */

#define MAX_WINDOWS 256

/* Opens the process that was found, if it may be ended. Everything is checked
 * through the returned handle, and its PID cannot be reused while that handle
 * is open, so acting on either afterwards is safe. */
static DWORD OpenForExit(const FindResult *r, DWORD access, HANDLE *result)
{
    FILETIME created, exited, kernel, user;
    HANDLE process;
    BOOL critical = TRUE;
    DWORD shellPid = 0, error = ERROR_SUCCESS;

    *result = NULL;

    if (r->pid == 0 || r->pid == 4 || r->pid == GetCurrentProcessId())
        return FIND_ERROR_BLOCKED;

    process = OpenProcess(access | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, r->pid);
    if (!process)
        return GetLastError() == ERROR_INVALID_PARAMETER ? FIND_ERROR_STALE : GetLastError();

    GetWindowThreadProcessId(GetShellWindow(), &shellPid);

    if (!GetProcessTimes(process, &created, &exited, &kernel, &user))
        error = GetLastError();
    else if ((((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime) !=
                 r->processCreateTime ||
             WaitForSingleObject(process, 0) != WAIT_TIMEOUT)
        error = FIND_ERROR_STALE;
    else if (!IsProcessCritical(process, &critical) || critical)
        error = FIND_ERROR_BLOCKED;
    else if (r->pid == shellPid)
        error = FIND_ERROR_SHELL;

    if (error != ERROR_SUCCESS)
        CloseHandle(process);
    else
        *result = process;
    return error;
}

typedef struct WindowList
{
    DWORD pid;
    BOOL  busy;
    int   count;
    HWND  windows[MAX_WINDOWS];
} WindowList;

static BOOL CALLBACK CollectWindow(HWND window, LPARAM parameter)
{
    WindowList *list = (WindowList *)parameter;
    HWND owner = GetWindow(window, GW_OWNER);
    WCHAR className[64] = L"";
    DWORD pid = 0;

    GetWindowThreadProcessId(window, &pid);

    /* Main windows only. Some frameworks give them a hidden owner. */
    if (pid != list->pid || !IsWindowVisible(window) || (owner && IsWindowVisible(owner)))
        return TRUE;

    /* Closing a console ends every program in it, with little time to save. */
    GetClassNameW(window, className, ARRAYSIZE(className));
    if (wcscmp(className, L"ConsoleWindowClass") == 0)
        return TRUE;

    /* A main window is disabled while one of its dialogs is open. */
    if (!IsWindowEnabled(window))
        list->busy = TRUE;

    if (list->count < MAX_WINDOWS)
        list->windows[list->count++] = window;
    return TRUE;
}

DWORD Find_CanEndProcess(const FindResult *r)
{
    HANDLE process;
    DWORD error = OpenForExit(r, 0, &process);

    if (process)
        CloseHandle(process);
    return error;
}

DWORD Find_WindowState(DWORD pid)
{
    WindowList list = { 0 };

    list.pid = pid;
    EnumWindows(CollectWindow, (LPARAM)&list);
    return !list.count ? FIND_ERROR_NO_WINDOW : list.busy ? FIND_ERROR_BUSY : ERROR_SUCCESS;
}

DWORD Find_RequestExit(const FindResult *r, HANDLE *process)
{
    WindowList list = { 0 };
    DWORD error = OpenForExit(r, 0, process);
    int i, posted = 0;

    if (error != ERROR_SUCCESS)
        return error;

    list.pid = r->pid;
    EnumWindows(CollectWindow, (LPARAM)&list);

    if (!list.count)
    {
        error = FIND_ERROR_NO_WINDOW;
    }
    else if (list.busy)
    {
        error = FIND_ERROR_BUSY;
    }
    else
    {
        for (i = 0; i < list.count; i++)
        {
            /* Posted, not sent: a hung app must not hang this one. */
            if (PostMessageW(list.windows[i], WM_CLOSE, 0, 0))
                posted++;
            else
                error = GetLastError();
        }
        if (posted)
            error = ERROR_SUCCESS;
    }

    if (error != ERROR_SUCCESS)
    {
        CloseHandle(*process);
        *process = NULL;
    }
    return error;
}

DWORD Find_ForceExit(const FindResult *r)
{
    HANDLE process;
    DWORD error = OpenForExit(r, PROCESS_TERMINATE, &process);

    if (error != ERROR_SUCCESS)
        return error;

    if (!TerminateProcess(process, 1))
        error = GetLastError();
    else if (WaitForSingleObject(process, 5000) != WAIT_OBJECT_0)
        error = WAIT_TIMEOUT;

    CloseHandle(process);
    return error;
}
